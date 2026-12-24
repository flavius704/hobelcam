// SPDX-License-Identifier: EUPL-1.2
#include "doc/item_changes.h"

#include <QSet>

#include <algorithm>
#include <functional>

namespace hobel::doc {

namespace {

using Layers = QHash<Id, LayerPtr>;

Layers layersOf(const Project& project) {
    Layers layers;
    for (const SheetPtr& sheet : project.sheets)
        for (const LayerPtr& layer : sheet->layers)
            layers.insert(layer->id, layer);
    return layers;
}

// Without what the protocol does not count, such as its objects.
bool sameProperties(const Layer& a, const Layer& b) {
    return a.name == b.name && a.colour == b.colour && a.visible == b.visible &&
           a.locked == b.locked;
}

bool sameOrder(const Layer& a, const Layer& b) {
    return std::equal(
        a.objects.begin(), a.objects.end(), b.objects.begin(), b.objects.end(),
        [](const ObjectPtr& x, const ObjectPtr& y) { return x == y || x->id == y->id; });
}

} // namespace

void ItemChanges::record(std::int64_t revision, ClientId client, const Project& before,
                         const Project& after, const Delta& delta) {
    QSet<std::uint64_t> objects;
    objects.reserve(qsizetype(delta.objects.size() + delta.deleted.size()));
    m_items.reserve(m_items.size() + qsizetype(delta.created.size()));
    const auto add = [&](const Id& id) {
        if (kindOf(id) != IdKind::Object)
            return;
        const std::uint64_t key = idKey(id);
        objects.insert(key);
        note(m_items, key, revision, client);
    };
    for (const ObjectPtr& object : delta.objects) // new ones too
        add(object->id);
    for (const Id& id : delta.deleted)
        add(id);

    // The groups around a changed object, and whether there is one at all.
    const std::function<bool(const std::vector<ObjectPtr>&)> walk =
        [&](const std::vector<ObjectPtr>& list) {
            bool any = false;
            for (const ObjectPtr& object : list) {
                if (const auto* group = std::get_if<Group>(&object->content);
                    group && walk(group->children)) {
                    note(m_items, idKey(object->id), revision, client);
                    any = true;
                }
                any = any || objects.contains(idKey(object->id));
            }
            return any;
        };

    const Layers old = layersOf(before);
    const Layers now = layersOf(after);
    // Both versions: an object that moved or is gone changed the place it was in.
    const auto compare = [&](const Layers& layers, const Layers& others) {
        for (const LayerPtr& layer : layers) {
            const LayerPtr other = others.value(layer->id);
            if (layer == other)
                continue;
            if (!other || !sameProperties(*layer, *other))
                note(m_items, idKey(layer->id), revision, client);
            const bool touched = walk(layer->objects); // always, for the groups
            if (touched || (other && !sameOrder(*layer, *other)))
                note(m_contents, idKey(layer->id), revision, client);
        }
    };
    compare(old, now);
    compare(now, old);
}

bool ItemChanges::changedByOthers(const Id& id, std::int64_t since, ClientId client) const {
    return changed(m_items, id, since, client);
}

bool ItemChanges::contentsChangedByOthers(const Id& layer, std::int64_t since,
                                          ClientId client) const {
    return changed(m_contents, layer, since, client);
}

void ItemChanges::clear() {
    m_items.clear();
    m_contents.clear();
}

void ItemChanges::note(Items& items, std::uint64_t key, std::int64_t revision, ClientId client) {
    const auto it = items.find(key);
    if (it == items.end()) {
        items.insert(key, {revision, client, -1});
        return;
    }
    if (it->client != client) {
        it->byAnother = it->revision;
        it->client = client;
    }
    it->revision = revision;
}

bool ItemChanges::changed(const Items& items, const Id& id, std::int64_t since, ClientId client) {
    // Clients may ask for anything that reads as an id.
    const auto it = isId(id) ? items.constFind(idKey(id)) : items.constEnd();
    if (it == items.constEnd())
        return false;
    return (it->client == client ? it->byAnother : it->revision) > since;
}

} // namespace hobel::doc
