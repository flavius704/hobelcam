// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace hobel::doc::detail {

void insertAbove(Project& project, const std::vector<ObjectPlace>& places,
                 std::vector<std::vector<ObjectPtr>> copies) {
    Replacements by;
    by.reserve(qsizetype(places.size()));
    for (std::size_t i = 0; i < places.size(); ++i) {
        std::vector<ObjectPtr>& those = copies[i];
        those.insert(those.begin(), places[i].object);
        by.insert(places[i].object->id, std::move(those));
    }
    replaceObjects(project, by);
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
        replaceLayer(context.project(), edited(*target->layer, [&](Layer& layer) {
                         for (auto& made : copies)
                             layer.objects.push_back(std::move(made.front()));
                     }));
    } else {
        insertAbove(context.project(), places.value(), std::move(copies));
    }
    return QJsonObject{{QStringLiteral("ids"), ids}};
}

Result<QJsonObject> remove(CommandContext& context, const Arguments& arguments) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    Replacements none;
    for (const ObjectPlace& place : places.value())
        none.insert(place.object->id, {});
    replaceObjects(context.project(), none);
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
    made.children.reserve(places.value().size());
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
    // The group goes where the topmost of them was.
    Replacements by;
    for (const ObjectPlace& place : places.value())
        by.insert(place.object->id, {});
    by[top.object->id] = {std::make_shared<const Object>(Object{id.value(), std::move(made), {}})};
    replaceObjects(context.project(), by);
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
    Replacements by;
    for (const ObjectPlace& place : places.value()) {
        const auto& children = std::get<Group>(place.object->content).children;
        for (const ObjectPtr& child : children)
            ids.append(child->id);
        by.insert(place.object->id, children);
    }
    replaceObjects(context.project(), by);
    return QJsonObject{{QStringLiteral("ids"), ids}};
}

// `chosen` says for each place in `objects` whether what is there moves.
void toOneEnd(std::vector<ObjectPtr>& objects, const std::vector<bool>& chosen, bool front) {
    std::vector<ObjectPtr> first, last;
    for (std::size_t i = 0; i < objects.size(); ++i)
        (chosen[i] == front ? last : first).push_back(std::move(objects[i]));
    std::move(last.begin(), last.end(), std::back_inserter(first));
    objects = std::move(first);
}

// From the end they move towards, so that neighbours move together, and those already at that
// end stay and hold up the ones next to them.
void oneStep(std::vector<ObjectPtr>& objects, std::vector<bool> chosen, bool up) {
    const std::size_t count = objects.size();
    const auto place = [&](std::size_t i) { return up ? count - 1 - i : i; };
    for (std::size_t i = 1; i < count; ++i) {
        const std::size_t from = place(i);
        const std::size_t to = place(i - 1);
        if (!chosen[from] || chosen[to])
            continue;
        std::swap(objects[from], objects[to]);
        chosen[from] = false; // the one that came back is passed by the next
    }
}

Result<QJsonObject> reorder(CommandContext& context, const Arguments& arguments) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    const QString to = arguments.text("to");
    const bool up = to == u"front" || to == u"up";
    const bool isStep = to == u"up" || to == u"down";

    qint64 moved = 0;
    const std::vector<ObjectPlace>& all = places.value();
    // Those of one layer follow each other in document order.
    for (std::size_t begin = 0, end = 0; begin < all.size(); begin = end) {
        const Layer& layer = *all[begin].layer;
        std::vector<bool> chosen(layer.objects.size(), false);
        for (; end < all.size() && all[end].layer == &layer; ++end)
            chosen[all[end].position] = true;
        std::vector<ObjectPtr> objects = layer.objects;
        if (isStep)
            oneStep(objects, chosen, up);
        else
            toOneEnd(objects, chosen, up);
        QHash<const Object*, std::size_t> now;
        now.reserve(qsizetype(objects.size()));
        for (std::size_t i = 0; i < objects.size(); ++i)
            now.insert(objects[i].get(), i);
        for (std::size_t i = begin; i < end; ++i)
            moved += now.value(all[i].object.get()) != all[i].position;
        replaceLayer(context.project(),
                     edited(layer, [&objects](Layer& l) { l.objects = std::move(objects); }));
    }
    return QJsonObject{{QStringLiteral("moved"), moved}};
}

// The object with every live shape and text in it made an ordinary path, or itself
// when there is none. `count` grows by the number converted.
ObjectPtr plain(const ObjectPtr& object, qint64& count) {
    if (const auto* group = std::get_if<Group>(&object->content)) {
        Group changed;
        changed.children.reserve(group->children.size());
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
    Replacements by;
    for (const ObjectPlace& place : places.value())
        if (ObjectPtr result = plain(place.object, count); result != place.object)
            by.insert(place.object->id, {std::move(result)});
    replaceObjects(context.project(), by);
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
    all.push_back(withDetails(
        declare(
            "arrange.reorder", "Move objects in front of or behind others on their layer.",
            kModifies,
            {objectsField(),
             Field::choice("to", "The front or the back of the layer, or one place up or down.",
                           {QStringLiteral("front"), QStringLiteral("up"), QStringLiteral("down"),
                            QStringLiteral("back")})
                 .require()},
            {Field::integer("moved", "How many top-level objects changed their place.").require()},
            reorder),
        "Each layer's objects are ordered on their own and keep their order among themselves. "
        "up and down pass one object that is not chosen, whether or not the two overlap, and "
        "one that has none to pass stays. Refused with locked if an object is on a locked "
        "layer."));
    return all;
}

} // namespace hobel::doc::detail
