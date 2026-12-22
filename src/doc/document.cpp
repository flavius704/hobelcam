// SPDX-License-Identifier: EUPL-1.2
#include "doc/document.h"

#include <QHash>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <functional>

namespace hobel::doc {

namespace {

template <typename P> std::vector<Id> idsOf(const std::vector<P>& items) {
    std::vector<Id> ids;
    ids.reserve(items.size());
    for (const auto& item : items)
        ids.push_back(item ? item->id : Id());
    return ids;
}

const Group* asGroup(const Object& object) { return std::get_if<Group>(&object.content); }

// ---- Indexes for comparing versions

struct Entry {
    IdKind kind = IdKind::Object;
    const void* pointer = nullptr;
    Id parent;
};

using Index = QHash<Id, Entry>;

void indexObjects(const std::vector<ObjectPtr>& objects, const Id& parent, Index& index) {
    for (const ObjectPtr& object : objects) {
        index.insert(object->id, {IdKind::Object, object.get(), parent});
        if (const Group* group = asGroup(*object))
            indexObjects(group->children, object->id, index);
    }
}

Index indexOf(const Project& project) {
    Index index;
    for (const SheetPtr& sheet : project.sheets) {
        index.insert(sheet->id, {IdKind::Sheet, sheet.get(), Id()});
        for (const LayerPtr& layer : sheet->layers) {
            index.insert(layer->id, {IdKind::Layer, layer.get(), sheet->id});
            indexObjects(layer->objects, layer->id, index);
        }
    }
    return index;
}

// ---- Editing along a path of positions

// Positions from the list down to the object with the id: the last one is in the
// innermost list.
bool pathTo(const std::vector<ObjectPtr>& objects, const Id& id, std::vector<std::size_t>& path) {
    for (std::size_t i = 0; i < objects.size(); ++i) {
        path.push_back(i);
        if (objects[i]->id == id)
            return true;
        if (const Group* group = asGroup(*objects[i]); group && pathTo(group->children, id, path))
            return true;
        path.pop_back();
    }
    return false;
}

using ListEdit = std::function<void(std::vector<ObjectPtr>& list, std::size_t position)>;

// Copies the lists and groups along the path, and lets `edit` change the innermost
// list at the last position.
void editAlong(std::vector<ObjectPtr>& list, const std::vector<std::size_t>& path,
               std::size_t depth, const ListEdit& edit) {
    const std::size_t at = path[depth];
    if (depth + 1 == path.size()) {
        edit(list, at);
        return;
    }
    auto copy = std::make_shared<Object>(*list[at]);
    editAlong(std::get<Group>(copy->content).children, path, depth + 1, edit);
    list[at] = std::move(copy);
}

// Finds the object with the id on any layer and edits the list it is in.
bool editObjectList(Project& project, const Id& id, const ListEdit& edit) {
    for (SheetPtr& sheet : project.sheets) {
        for (std::size_t l = 0; l < sheet->layers.size(); ++l) {
            std::vector<std::size_t> path;
            if (!pathTo(sheet->layers[l]->objects, id, path))
                continue;
            auto layer = std::make_shared<Layer>(*sheet->layers[l]);
            editAlong(layer->objects, path, 0, edit);
            auto newSheet = std::make_shared<Sheet>(*sheet);
            newSheet->layers[l] = std::move(layer);
            sheet = std::move(newSheet);
            return true;
        }
    }
    return false;
}

bool editLayer(Project& project, const Id& id,
               const std::function<void(std::vector<LayerPtr>&, std::size_t)>& edit) {
    for (SheetPtr& sheet : project.sheets) {
        for (std::size_t l = 0; l < sheet->layers.size(); ++l) {
            if (sheet->layers[l]->id != id)
                continue;
            auto newSheet = std::make_shared<Sheet>(*sheet);
            edit(newSheet->layers, l);
            sheet = std::move(newSheet);
            return true;
        }
    }
    return false;
}

bool sameObjectContent(const Object& a, const Object& b);

bool sameObjectLists(const std::vector<ObjectPtr>& a, const std::vector<ObjectPtr>& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                      [](const ObjectPtr& x, const ObjectPtr& y) {
                          return x == y || sameObjectContent(*x, *y);
                      });
}

bool sameObjectContent(const Object& a, const Object& b) {
    if (!sameOwnData(a, b))
        return false;
    const Group* ga = asGroup(a);
    return !ga || sameObjectLists(ga->children, asGroup(b)->children);
}

template <typename P> void sortById(std::vector<P>& items) {
    std::sort(items.begin(), items.end(), [](const P& x, const P& y) { return x->id < y->id; });
}

} // namespace

QString alignName(TextAlign align) {
    switch (align) {
    case TextAlign::Center:
        return QStringLiteral("center");
    case TextAlign::Right:
        return QStringLiteral("right");
    case TextAlign::Left:
        break;
    }
    return QStringLiteral("left");
}

std::optional<TextAlign> alignNamed(QStringView name) {
    for (const TextAlign align : {TextAlign::Left, TextAlign::Center, TextAlign::Right})
        if (name == alignName(align))
            return align;
    return std::nullopt;
}

std::optional<std::int64_t> idNumber(const QString& text) {
    if (text.size() < 2 || text.size() > 17)
        return std::nullopt;
    const QChar letter = text[0];
    if (letter != QLatin1Char('s') && letter != QLatin1Char('l') && letter != QLatin1Char('v'))
        return std::nullopt;
    if (text[1] == QLatin1Char('0'))
        return std::nullopt;
    std::int64_t number = 0;
    for (qsizetype i = 1; i < text.size(); ++i) {
        const char16_t c = text[i].unicode();
        if (c < u'0' || c > u'9')
            return std::nullopt;
        number = number * 10 + (c - u'0');
    }
    if (number > kLastIdNumber)
        return std::nullopt;
    return number;
}

// ---- Comparing

bool sameOwnData(const Object& a, const Object& b) {
    if (a.id != b.id || a.unknown != b.unknown || a.content.index() != b.content.index())
        return false;
    if (const Path* pa = std::get_if<Path>(&a.content))
        return *pa == std::get<Path>(b.content);
    return idsOf(asGroup(a)->children) == idsOf(asGroup(b)->children);
}

bool sameOwnData(const Layer& a, const Layer& b) {
    return a.id == b.id && a.name == b.name && a.colour == b.colour && a.visible == b.visible &&
           a.locked == b.locked && a.unknown == b.unknown &&
           a.unknownAttributes == b.unknownAttributes && idsOf(a.objects) == idsOf(b.objects);
}

bool sameOwnData(const Sheet& a, const Sheet& b) {
    return a.id == b.id && a.name == b.name && a.size == b.size && a.activeLayer == b.activeLayer &&
           a.unknown == b.unknown && a.rootAttributes == b.rootAttributes &&
           a.wrapperAttributes == b.wrapperAttributes && idsOf(a.layers) == idsOf(b.layers);
}

bool sameOwnData(const Project& a, const Project& b) {
    return a.name == b.name && a.units == b.units && a.defaultSize == b.defaultSize &&
           a.minorVersion == b.minorVersion && a.unknown == b.unknown &&
           a.unknownNext == b.unknownNext && a.unknownManifest == b.unknownManifest &&
           a.extensions == b.extensions && idsOf(a.sheets) == idsOf(b.sheets);
}

bool sameContent(const Project& a, const Project& b) {
    if (!sameOwnData(a, b) || a.next != b.next)
        return false;
    for (std::size_t s = 0; s < a.sheets.size(); ++s) {
        const Sheet& sa = *a.sheets[s];
        const Sheet& sb = *b.sheets[s];
        if (&sa == &sb)
            continue;
        if (!sameOwnData(sa, sb))
            return false;
        for (std::size_t l = 0; l < sa.layers.size(); ++l)
            if (sa.layers[l] != sb.layers[l] &&
                (!sameOwnData(*sa.layers[l], *sb.layers[l]) ||
                 !sameObjectLists(sa.layers[l]->objects, sb.layers[l]->objects)))
                return false;
    }
    return true;
}

// ---- Soundness

QStringList problems(const Project& project) {
    QStringList found;
    QSet<Id> seen;
    const auto checkId = [&](const Id& id, IdKind kind, const QString& what) {
        const auto number = idNumber(id);
        if (!number || kindOf(id) != kind) {
            found << QStringLiteral("%1 has the id \"%2\", which is not a %1 id.").arg(what, id);
            return;
        }
        if (seen.contains(id))
            found << QStringLiteral("The id %1 is used twice.").arg(id);
        seen.insert(id);
        const std::int64_t next = kind == IdKind::Sheet   ? project.next.sheet
                                  : kind == IdKind::Layer ? project.next.layer
                                                          : project.next.object;
        if (*number >= next)
            found << QStringLiteral("The id %1 is not below the next free number %2.")
                         .arg(id)
                         .arg(next);
    };
    const auto checkSize = [&](const Size& size, const Id& id) {
        for (double v : {size.width, size.height})
            if (!(v > 0.0) || !(v <= kLargestDimension))
                found << QStringLiteral("The size of %1 is not between 0 and %2 mm.")
                             .arg(id)
                             .arg(kLargestDimension, 0, 'f', 0);
    };
    std::function<void(const std::vector<ObjectPtr>&)> checkObjects =
        [&](const std::vector<ObjectPtr>& objects) {
            for (const ObjectPtr& object : objects) {
                if (!object) {
                    found << QStringLiteral("An object is missing.");
                    continue;
                }
                checkId(object->id, IdKind::Object, QStringLiteral("object"));
                if (const Group* group = asGroup(*object)) {
                    if (group->children.empty())
                        found << QStringLiteral("The group %1 is empty.").arg(object->id);
                    checkObjects(group->children);
                } else if (std::get<Path>(object->content).contours.empty()) {
                    found << QStringLiteral("The path %1 has no contour.").arg(object->id);
                }
            }
        };

    for (const std::int64_t n : {project.next.sheet, project.next.layer, project.next.object})
        if (n < 1 || n > kLastIdNumber)
            found << QStringLiteral("A next free id number is out of range.");
    checkSize(project.defaultSize, QStringLiteral("the project"));
    if (project.sheets.empty())
        found << QStringLiteral("The project has no sheet.");
    for (const SheetPtr& sheet : project.sheets) {
        if (!sheet) {
            found << QStringLiteral("A sheet is missing.");
            continue;
        }
        checkId(sheet->id, IdKind::Sheet, QStringLiteral("sheet"));
        checkSize(sheet->size, sheet->id);
        if (sheet->layers.empty())
            found << QStringLiteral("The sheet %1 has no layer.").arg(sheet->id);
        bool active = false;
        for (const LayerPtr& layer : sheet->layers) {
            if (!layer) {
                found << QStringLiteral("A layer is missing.");
                continue;
            }
            checkId(layer->id, IdKind::Layer, QStringLiteral("layer"));
            active = active || layer->id == sheet->activeLayer;
            checkObjects(layer->objects);
        }
        if (!active)
            found << QStringLiteral("The active layer %1 is not on the sheet %2.")
                         .arg(sheet->activeLayer, sheet->id);
    }
    return found;
}

// ---- Finding

IdKind kindOf(const Id& id) {
    Q_ASSERT(!id.isEmpty());
    return id[0] == QLatin1Char('s')   ? IdKind::Sheet
           : id[0] == QLatin1Char('l') ? IdKind::Layer
                                       : IdKind::Object;
}

bool isId(const QString& text) { return idNumber(text).has_value(); }

const Sheet* findSheet(const Project& project, const Id& id) {
    for (const SheetPtr& sheet : project.sheets)
        if (sheet->id == id)
            return sheet.get();
    return nullptr;
}

std::optional<LayerPlace> findLayer(const Project& project, const Id& id) {
    for (const SheetPtr& sheet : project.sheets)
        for (const LayerPtr& layer : sheet->layers)
            if (layer->id == id)
                return LayerPlace{sheet.get(), layer.get()};
    return std::nullopt;
}

std::optional<ObjectPlace> findObject(const Project& project, const Id& id) {
    for (const SheetPtr& sheet : project.sheets) {
        for (const LayerPtr& layer : sheet->layers) {
            std::vector<std::size_t> path;
            if (!pathTo(layer->objects, id, path))
                continue;
            ObjectPlace place{sheet.get(), layer.get(), nullptr, nullptr, path.back()};
            const std::vector<ObjectPtr>* list = &layer->objects;
            for (std::size_t depth = 0; depth + 1 < path.size(); ++depth) {
                place.group = (*list)[path[depth]].get();
                list = &asGroup(*place.group)->children;
            }
            place.object = (*list)[path.back()];
            return place;
        }
    }
    return std::nullopt;
}

// ---- Changing

bool replaceSheet(Project& project, SheetPtr sheet) {
    for (SheetPtr& old : project.sheets)
        if (old->id == sheet->id) {
            old = std::move(sheet);
            return true;
        }
    return false;
}

bool replaceLayer(Project& project, LayerPtr layer) {
    const Id id = layer->id;
    return editLayer(project, id, [&](std::vector<LayerPtr>& layers, std::size_t at) {
        layers[at] = std::move(layer);
    });
}

bool replaceObject(Project& project, ObjectPtr object) {
    const Id id = object->id;
    return editObjectList(project, id, [&](std::vector<ObjectPtr>& list, std::size_t at) {
        list[at] = std::move(object);
    });
}

bool insertObject(Project& project, const Id& into, std::size_t position, ObjectPtr object) {
    const auto insert = [&](std::vector<ObjectPtr>& list) {
        list.insert(list.begin() + static_cast<std::ptrdiff_t>(std::min(position, list.size())),
                    std::move(object));
    };
    if (!isId(into))
        return false;
    if (kindOf(into) == IdKind::Layer)
        return editLayer(project, into, [&](std::vector<LayerPtr>& layers, std::size_t at) {
            auto layer = std::make_shared<Layer>(*layers[at]);
            insert(layer->objects);
            layers[at] = std::move(layer);
        });
    const auto place = findObject(project, into);
    if (!place || !asGroup(*place->object))
        return false;
    return editObjectList(project, into, [&](std::vector<ObjectPtr>& list, std::size_t at) {
        auto copy = std::make_shared<Object>(*list[at]);
        insert(std::get<Group>(copy->content).children);
        list[at] = std::move(copy);
    });
}

bool removeItem(Project& project, const Id& id) {
    if (!isId(id))
        return false;
    switch (kindOf(id)) {
    case IdKind::Sheet: {
        const auto at = std::find_if(project.sheets.begin(), project.sheets.end(),
                                     [&](const SheetPtr& s) { return s->id == id; });
        if (at == project.sheets.end())
            return false;
        project.sheets.erase(at);
        return true;
    }
    case IdKind::Layer:
        return editLayer(project, id, [](std::vector<LayerPtr>& layers, std::size_t at) {
            layers.erase(layers.begin() + static_cast<std::ptrdiff_t>(at));
        });
    case IdKind::Object:
        return editObjectList(project, id, [](std::vector<ObjectPtr>& list, std::size_t at) {
            list.erase(list.begin() + static_cast<std::ptrdiff_t>(at));
        });
    }
    return false;
}

// ---- Differences

bool Delta::empty() const {
    return !project && sheets.empty() && layers.empty() && objects.empty() && deleted.empty();
}

Delta difference(const Project& before, const Project& after) {
    Delta delta;
    delta.next = after.next;
    if (!sameOwnData(before, after))
        delta.project = std::make_shared<const Project>(after);
    if (before.sheets == after.sheets)
        return delta;

    const Index old = indexOf(before);
    QSet<Id> present;
    // True if the item is new, moved, or its own data changed.
    const auto differs = [&](const Id& id, const void* pointer, const Id& parent,
                             const auto& same) {
        present.insert(id);
        const auto it = old.constFind(id);
        if (it == old.constEnd()) {
            delta.created.push_back(id);
            return true;
        }
        if (it->parent != parent)
            return true;
        return it->pointer != pointer && !same(it->pointer);
    };
    std::function<void(const std::vector<ObjectPtr>&, const Id&)> walk =
        [&](const std::vector<ObjectPtr>& objects, const Id& parent) {
            for (const ObjectPtr& object : objects) {
                if (differs(object->id, object.get(), parent, [&](const void* p) {
                        return sameOwnData(*static_cast<const Object*>(p), *object);
                    }))
                    delta.objects.push_back(object);
                if (const Group* group = asGroup(*object))
                    walk(group->children, object->id);
            }
        };
    for (const SheetPtr& sheet : after.sheets) {
        if (differs(sheet->id, sheet.get(), Id(), [&](const void* p) {
                return sameOwnData(*static_cast<const Sheet*>(p), *sheet);
            }))
            delta.sheets.push_back(sheet);
        for (const LayerPtr& layer : sheet->layers) {
            if (differs(layer->id, layer.get(), sheet->id, [&](const void* p) {
                    return sameOwnData(*static_cast<const Layer*>(p), *layer);
                }))
                delta.layers.push_back(layer);
            walk(layer->objects, layer->id);
        }
    }
    for (auto it = old.constBegin(); it != old.constEnd(); ++it)
        if (!present.contains(it.key()))
            delta.deleted.push_back(it.key());
    sortById(delta.sheets);
    sortById(delta.layers);
    sortById(delta.objects);
    std::sort(delta.created.begin(), delta.created.end());
    std::sort(delta.deleted.begin(), delta.deleted.end());
    return delta;
}

std::optional<Project> apply(const Project& before, const Delta& delta) {
    QHash<Id, SheetPtr> oldSheets;
    QHash<Id, LayerPtr> oldLayers;
    QHash<Id, ObjectPtr> oldObjects;
    std::function<void(const std::vector<ObjectPtr>&)> collect =
        [&](const std::vector<ObjectPtr>& objects) {
            for (const ObjectPtr& object : objects) {
                oldObjects.insert(object->id, object);
                if (const Group* group = asGroup(*object))
                    collect(group->children);
            }
        };
    for (const SheetPtr& sheet : before.sheets) {
        oldSheets.insert(sheet->id, sheet);
        for (const LayerPtr& layer : sheet->layers) {
            oldLayers.insert(layer->id, layer);
            collect(layer->objects);
        }
    }

    QHash<Id, SheetPtr> newSheets;
    QHash<Id, LayerPtr> newLayers;
    QHash<Id, ObjectPtr> newObjects;
    for (const SheetPtr& s : delta.sheets)
        newSheets.insert(s->id, s);
    for (const LayerPtr& l : delta.layers)
        newLayers.insert(l->id, l);
    for (const ObjectPtr& o : delta.objects)
        newObjects.insert(o->id, o);
    const QSet<Id> deleted(delta.deleted.begin(), delta.deleted.end());
    const QSet<Id> created(delta.created.begin(), delta.created.end());
    if (created.size() != qsizetype(delta.created.size()) ||
        newSheets.size() != qsizetype(delta.sheets.size()) ||
        newLayers.size() != qsizetype(delta.layers.size()) ||
        newObjects.size() != qsizetype(delta.objects.size()))
        return std::nullopt;

    QSet<Id> placed;
    bool sound = true;
    // A record replaces the old item of that id; without one the old item stays, with
    // its contents built again only if something in them has a record.
    const auto pick = [&](const Id& id, const auto& records, const auto& olds) {
        using P = std::decay_t<decltype(records.value(id))>;
        if (deleted.contains(id) || placed.contains(id)) {
            sound = false;
            return std::pair<P, bool>{};
        }
        placed.insert(id);
        if (const auto it = records.constFind(id); it != records.constEnd())
            return std::pair<P, bool>{*it, true};
        if (const auto it = olds.constFind(id); it != olds.constEnd())
            return std::pair<P, bool>{*it, false};
        sound = false;
        return std::pair<P, bool>{};
    };
    std::function<ObjectPtr(const Id&)> buildObject = [&](const Id& id) -> ObjectPtr {
        auto [object, recorded] = pick(id, newObjects, oldObjects);
        if (!object)
            return nullptr;
        const Group* group = asGroup(*object);
        if (!group)
            return object;
        std::vector<ObjectPtr> children;
        for (const ObjectPtr& child : group->children)
            if (ObjectPtr built = buildObject(child->id))
                children.push_back(std::move(built));
            else
                return nullptr;
        if (!recorded && children == group->children)
            return object;
        auto copy = std::make_shared<Object>(*object);
        std::get<Group>(copy->content).children = std::move(children);
        return copy;
    };
    const auto buildLayer = [&](const Id& id) -> LayerPtr {
        auto [layer, recorded] = pick(id, newLayers, oldLayers);
        if (!layer)
            return nullptr;
        std::vector<ObjectPtr> objects;
        for (const ObjectPtr& object : layer->objects)
            if (ObjectPtr built = buildObject(object->id))
                objects.push_back(std::move(built));
            else
                return nullptr;
        if (!recorded && objects == layer->objects)
            return layer;
        auto copy = std::make_shared<Layer>(*layer);
        copy->objects = std::move(objects);
        return copy;
    };
    const auto buildSheet = [&](const Id& id) -> SheetPtr {
        auto [sheet, recorded] = pick(id, newSheets, oldSheets);
        if (!sheet)
            return nullptr;
        std::vector<LayerPtr> layers;
        for (const LayerPtr& layer : sheet->layers)
            if (LayerPtr built = buildLayer(layer->id))
                layers.push_back(std::move(built));
            else
                return nullptr;
        if (!recorded && layers == sheet->layers)
            return sheet;
        auto copy = std::make_shared<Sheet>(*sheet);
        copy->layers = std::move(layers);
        return copy;
    };

    Project after = delta.project ? *delta.project : before;
    after.next = delta.next;
    for (SheetPtr& sheet : after.sheets) {
        sheet = buildSheet(sheet->id);
        if (!sheet)
            return std::nullopt;
    }
    // Every record used, and every old item kept or deleted.
    if (!sound)
        return std::nullopt;
    const auto allPlaced = [&](const auto& records) {
        for (auto it = records.constBegin(); it != records.constEnd(); ++it)
            if (!placed.contains(it.key()))
                return false;
        return true;
    };
    if (!allPlaced(newSheets) || !allPlaced(newLayers) || !allPlaced(newObjects))
        return std::nullopt;
    const auto existed = [&](const Id& id) {
        return oldSheets.contains(id) || oldLayers.contains(id) || oldObjects.contains(id);
    };
    for (const Id& id : deleted)
        if (!existed(id) || created.contains(id))
            return std::nullopt;
    for (const Id& id : placed)
        if (existed(id) == created.contains(id))
            return std::nullopt;
    // Records of created ids are all placed, so this counts the old items kept.
    const qsizetype oldCount = oldSheets.size() + oldLayers.size() + oldObjects.size();
    if (placed.size() - created.size() + deleted.size() != oldCount)
        return std::nullopt;
    return after;
}

ChangedIds changedIds(const Delta& delta) {
    ChangedIds ids;
    ids.created = delta.created;
    const QSet<Id> created(delta.created.begin(), delta.created.end());
    const auto add = [&](const Id& id) {
        if (!created.contains(id))
            ids.changed.push_back(id);
    };
    for (const SheetPtr& s : delta.sheets)
        add(s->id);
    for (const LayerPtr& l : delta.layers)
        add(l->id);
    for (const ObjectPtr& o : delta.objects)
        add(o->id);
    ids.deleted = delta.deleted;
    std::sort(ids.created.begin(), ids.created.end());
    std::sort(ids.changed.begin(), ids.changed.end());
    std::sort(ids.deleted.begin(), ids.deleted.end());
    return ids;
}

} // namespace hobel::doc
