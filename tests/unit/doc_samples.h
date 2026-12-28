// SPDX-License-Identifier: EUPL-1.2
#pragma once

// Small projects and random edits for the document and session tests.

#include "doc/document.h"

#include <QString>

#include <random>

namespace hobel::test {

inline doc::Id nextId(doc::Project& project, doc::IdKind kind) {
    switch (kind) {
    case doc::IdKind::Sheet:
        return QStringLiteral("s%1").arg(project.next.sheet++);
    case doc::IdKind::Layer:
        return QStringLiteral("l%1").arg(project.next.layer++);
    case doc::IdKind::Object:
        break;
    }
    return QStringLiteral("v%1").arg(project.next.object++);
}

inline doc::ObjectPtr square(const doc::Id& id, double x, double y, double side = 1.0) {
    auto contour = geom::ContourBuilder({x, y})
                       .lineTo({x + side, y})
                       .lineTo({x + side, y + side})
                       .lineTo({x, y + side})
                       .close();
    doc::Path path;
    path.contours.push_back(*contour);
    return std::make_shared<const doc::Object>(doc::Object{id, std::move(path), {}});
}

inline doc::ObjectPtr group(const doc::Id& id, std::vector<doc::ObjectPtr> children) {
    return std::make_shared<const doc::Object>(
        doc::Object{id, doc::Group{std::move(children)}, {}});
}

inline doc::LayerPtr layer(const doc::Id& id, const QString& name,
                           std::vector<doc::ObjectPtr> objects = {}) {
    doc::Layer layer;
    layer.id = id;
    layer.name = name;
    layer.colour = {0, 0, 255};
    layer.objects = std::move(objects);
    return std::make_shared<const doc::Layer>(std::move(layer));
}

inline doc::SheetPtr sheet(const doc::Id& id, const QString& name,
                           std::vector<doc::LayerPtr> layers) {
    doc::Sheet sheet;
    sheet.id = id;
    sheet.name = name;
    sheet.size = {600.0, 400.0};
    sheet.activeLayer = layers.front()->id;
    sheet.layers = std::move(layers);
    return std::make_shared<const doc::Sheet>(std::move(sheet));
}

// One sheet s1 with one empty layer l1.
inline doc::Project emptyProject() {
    doc::Project project;
    project.name = QStringLiteral("Test");
    project.defaultSize = {600.0, 400.0};
    project.next = {2, 2, 1};
    project.sheets.push_back(sheet(QStringLiteral("s1"), QStringLiteral("Sheet 1"),
                                   {layer(QStringLiteral("l1"), QStringLiteral("Layer 1"))}));
    return project;
}

// Every object id, at every depth, in drawing order.
inline std::vector<doc::Id> objectIds(const doc::Project& project) {
    std::vector<doc::Id> ids;
    std::function<void(const std::vector<doc::ObjectPtr>&)> walk =
        [&](const std::vector<doc::ObjectPtr>& objects) {
            for (const auto& object : objects) {
                ids.push_back(object->id);
                if (const auto* g = std::get_if<doc::Group>(&object->content))
                    walk(g->children);
            }
        };
    for (const auto& s : project.sheets)
        for (const auto& l : s->layers)
            walk(l->objects);
    return ids;
}

inline std::vector<doc::Id> layerIds(const doc::Project& project) {
    std::vector<doc::Id> ids;
    for (const auto& s : project.sheets)
        for (const auto& l : s->layers)
            ids.push_back(l->id);
    return ids;
}

// Ids of groups and layers, the places an object can go.
inline std::vector<doc::Id> containerIds(const doc::Project& project) {
    std::vector<doc::Id> ids = layerIds(project);
    for (const doc::Id& id : objectIds(project))
        if (std::holds_alternative<doc::Group>(doc::findObject(project, id)->object->content))
            ids.push_back(id);
    return ids;
}

// One random edit through the functions of document.h. Keeps the project sound: no
// empty sheet or group, an active layer on every sheet. False if it did nothing.
inline bool randomEdit(doc::Project& project, std::mt19937& random) {
    const auto pick = [&](const auto& items) {
        return items[std::uniform_int_distribution<std::size_t>(0, items.size() - 1)(random)];
    };
    const auto coordinate = [&] { return double(std::uniform_int_distribution(0, 50)(random)); };
    const std::vector<doc::Id> objects = objectIds(project);
    switch (std::uniform_int_distribution(0, 9)(random)) {
    case 0:
    case 1: { // new path somewhere
        const doc::Id into = pick(containerIds(project));
        return doc::insertObject(project, into, random() % 4,
                                 square(nextId(project, doc::IdKind::Object), coordinate(),
                                        coordinate()));
    }
    case 2: { // change a path
        if (objects.empty())
            return false;
        const auto place = doc::findObject(project, pick(objects));
        if (!std::holds_alternative<doc::Path>(place->object->content))
            return false;
        return doc::replaceObject(project, square(place->object->id, coordinate(),
                                                  coordinate(), 2.0));
    }
    case 3: { // remove an object, unless it is the last in its group
        if (objects.empty())
            return false;
        const auto place = doc::findObject(project, pick(objects));
        if (place->group && std::get<doc::Group>(place->group->content).children.size() == 1)
            return false;
        return doc::removeItem(project, place->object->id);
    }
    case 4: { // group one object where it is
        if (objects.empty())
            return false;
        const auto place = doc::findObject(project, pick(objects));
        const doc::Id into = place->group ? place->group->id : place->layer->id;
        const std::size_t at = place->position;
        doc::removeItem(project, place->object->id);
        return doc::insertObject(project, into, at,
                                 group(nextId(project, doc::IdKind::Object), {place->object}));
    }
    case 5: { // move an object to another place
        if (objects.empty())
            return false;
        const auto place = doc::findObject(project, pick(objects));
        if (place->group && std::get<doc::Group>(place->group->content).children.size() == 1)
            return false;
        doc::Project changed = project;
        doc::removeItem(changed, place->object->id);
        const doc::Id into = pick(containerIds(changed));
        if (!doc::insertObject(changed, into, random() % 3, place->object))
            return false;
        project = std::move(changed);
        return true;
    }
    case 6: { // rename a layer
        const auto found = doc::findLayer(project, pick(layerIds(project)));
        auto copy = std::make_shared<doc::Layer>(*found->layer);
        copy->name += QStringLiteral("x");
        return doc::replaceLayer(project, std::move(copy));
    }
    case 7: { // new layer on a sheet
        const doc::SheetPtr s = pick(project.sheets);
        auto copy = std::make_shared<doc::Sheet>(*s);
        copy->layers.push_back(layer(nextId(project, doc::IdKind::Layer), QStringLiteral("New")));
        return doc::replaceSheet(project, std::move(copy));
    }
    case 8: { // new sheet, or remove one
        if (project.sheets.size() > 1 && random() % 2) {
            return doc::removeItem(project, pick(project.sheets)->id);
        }
        const doc::Id id = nextId(project, doc::IdKind::Sheet);
        project.sheets.push_back(
            sheet(id, QStringLiteral("New"),
                  {layer(nextId(project, doc::IdKind::Layer), QStringLiteral("Layer"))}));
        return true;
    }
    default: { // reorder sheets or rename the project
        if (project.sheets.size() > 1 && random() % 2) {
            std::swap(project.sheets.front(), project.sheets.back());
            return true;
        }
        project.name += QStringLiteral("y");
        return true;
    }
    }
}

// Room in the lists of objects that nothing uses. Undo keeps it with every version.
inline std::size_t roomToSpare(const std::vector<doc::ObjectPtr>& objects) {
    std::size_t spare = objects.capacity() - objects.size();
    for (const doc::ObjectPtr& object : objects)
        if (const auto* group = std::get_if<doc::Group>(&object->content))
            spare += roomToSpare(group->children);
    return spare;
}
inline std::size_t roomToSpare(const doc::Project& project) {
    std::size_t spare = 0;
    for (const doc::SheetPtr& sheet : project.sheets)
        for (const doc::LayerPtr& layer : sheet->layers)
            spare += roomToSpare(layer->objects);
    return spare;
}

} // namespace hobel::test
