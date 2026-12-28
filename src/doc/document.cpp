// SPDX-License-Identifier: EUPL-1.2
#include "doc/document.h"

#include <QHash>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <functional>
#include <iterator>
#include <unordered_set>

namespace hobel::doc {

namespace {

// The same ids in the same order. Items without one, which only an unsound project has, count
// as having an empty one.
template <typename P> bool sameIds(const std::vector<P>& a, const std::vector<P>& b) {
    const auto idOf = [](const P& item) { return item ? item->id : Id(); };
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                      [&](const P& x, const P& y) { return x == y || idOf(x) == idOf(y); });
}

const Group* asGroup(const Object& object) { return std::get_if<Group>(&object.content); }

// ---- Comparing versions

// An item with where it is. Only one that is not in both versions gets one.
template <typename P> struct Placed {
    std::uint64_t key = 0;
    std::uint64_t parent = 0; // 0 for a sheet
    P item;
};
template <typename P> using PlacedList = std::vector<Placed<P>>;

void addObjects(const std::vector<ObjectPtr>& objects, std::uint64_t parent,
                PlacedList<ObjectPtr>& to) {
    for (const ObjectPtr& object : objects) {
        const std::uint64_t key = idKey(object->id);
        to.push_back({key, parent, object});
        if (const Group* group = asGroup(*object))
            addObjects(group->children, key, to);
    }
}

// Adds what differs to the delta, all in the order of the ids: both lists are sorted, so that
// they can be gone through side by side.
template <typename P>
void compareItems(PlacedList<P>& old, PlacedList<P>& now, std::vector<P>& records, Delta& delta) {
    for (PlacedList<P>* list : {&old, &now})
        if (const auto less = [](const auto& a, const auto& b) { return a.key < b.key; };
            !std::is_sorted(list->begin(), list->end(), less))
            std::sort(list->begin(), list->end(), less);
    auto was = old.begin();
    for (const Placed<P>& is : now) {
        for (; was != old.end() && was->key < is.key; ++was)
            delta.deleted.push_back(was->item->id);
        if (was == old.end() || was->key != is.key) {
            delta.created.push_back(is.item->id);
            records.push_back(is.item);
            continue;
        }
        // New, moved, or its own data changed.
        if (was->parent != is.parent ||
            (was->item != is.item && !sameOwnData(*was->item, *is.item)))
            records.push_back(is.item);
        ++was;
    }
    for (; was != old.end(); ++was)
        delta.deleted.push_back(was->item->id);
}

// The objects of one list that are not in the other one too. Nothing about the shared ones
// can differ, not even in them, since an object never changes once it is made.
std::pair<std::vector<ObjectPtr>, std::vector<ObjectPtr>>
withoutShared(const std::vector<ObjectPtr>& a, const std::vector<ObjectPtr>& b) {
    // Mostly all but a few are the same, and then no set is needed.
    const auto [firstA, firstB] = std::mismatch(a.begin(), a.end(), b.begin(), b.end());
    const auto [lastA, lastB] = std::mismatch(a.rbegin(), std::make_reverse_iterator(firstA),
                                              b.rbegin(), std::make_reverse_iterator(firstB));
    const auto rest = [](auto first, auto last, auto otherFirst, auto otherLast) {
        std::unordered_set<const Object*> others;
        others.reserve(static_cast<std::size_t>(otherLast - otherFirst));
        for (auto it = otherFirst; it != otherLast; ++it)
            others.insert(it->get());
        std::vector<ObjectPtr> found;
        std::copy_if(first, last, std::back_inserter(found),
                     [&](const ObjectPtr& object) { return !others.contains(object.get()); });
        return found;
    };
    return {rest(firstA, lastA.base(), firstB, lastB.base()),
            rest(firstB, lastB.base(), firstA, lastA.base())};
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

// Every version kept for undo has a list of its own for each layer it changed. So the lists get no
// more room than they need, and none is made only to be thrown away: that would leave a gap that
// the next one, longer by one, does not fit in.
LayerPtr withObjects(const Layer& layer, std::vector<ObjectPtr> objects) {
    return std::make_shared<const Layer>(Layer{layer.id, layer.name, layer.colour, layer.visible,
                                               layer.locked, std::move(objects), layer.unknown,
                                               layer.unknownAttributes});
}

std::vector<ObjectPtr> withInserted(const std::vector<ObjectPtr>& list, std::size_t position,
                                    ObjectPtr object) {
    const auto at = list.begin() + static_cast<std::ptrdiff_t>(std::min(position, list.size()));
    std::vector<ObjectPtr> made;
    made.reserve(list.size() + 1);
    made.assign(list.begin(), at);
    made.push_back(std::move(object));
    made.insert(made.end(), at, list.end());
    return made;
}

// The list with the replacements made in it and in its groups, or nothing if it needs none.
// Takes the replacements it made off `left`, to stop looking after the last one.
std::optional<std::vector<ObjectPtr>> replacedIn(const std::vector<ObjectPtr>& list,
                                                 const Replacements& by, qsizetype& left) {
    std::optional<std::vector<ObjectPtr>> made;
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (left == 0) {
            if (made) {
                made->insert(made->end(), list.begin() + static_cast<std::ptrdiff_t>(i),
                             list.end());
                made->shrink_to_fit();
            }
            return made;
        }
        const ObjectPtr& object = list[i];
        const auto start = [&] {
            if (made)
                return;
            made.emplace();
            made->reserve(list.size());
            made->assign(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(i));
        };
        if (const auto it = by.constFind(object->id); it != by.constEnd()) {
            --left;
            start();
            made->insert(made->end(), it->begin(), it->end());
            continue;
        }
        if (const Group* group = asGroup(*object))
            if (auto children = replacedIn(group->children, by, left)) {
                start();
                made->push_back(std::make_shared<const Object>(
                    Object{object->id, Group{*std::move(children)}, object->unknown}));
                continue;
            }
        if (made)
            made->push_back(object);
    }
    if (made)
        made->shrink_to_fit();
    return made;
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

QString sideName(CurveSide side) {
    return side == CurveSide::Left ? QStringLiteral("left") : QStringLiteral("right");
}

std::optional<CurveSide> sideNamed(QStringView name) {
    for (const CurveSide side : {CurveSide::Left, CurveSide::Right})
        if (name == sideName(side))
            return side;
    return std::nullopt;
}

bool Path::isFromNewer() const {
    const auto* onCurve = std::get_if<CurveTextShape>(&live);
    return std::holds_alternative<UnknownShape>(live) || !unknownParams.empty() ||
           (onCurve && !onCurve->unknownCurve.empty());
}

qsizetype charactersIn(const QString& text) {
    // Every low surrogate ends a pair.
    return std::count_if(text.begin(), text.end(), [](QChar c) { return !c.isLowSurrogate(); });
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

std::uint64_t idKey(const Id& id) {
    Q_ASSERT(isId(id));
    std::uint64_t key = 0;
    for (qsizetype i = 1; i <= 16; ++i) // up to 16 digits, and none counts less than 0
        key = key * 11 + (i < id.size() ? std::uint64_t(id[i].unicode()) - u'0' + 1 : 0);
    return key | std::uint64_t(id[0].unicode()) << 56;
}

// ---- Comparing

bool sameOwnData(const Object& a, const Object& b) {
    if (a.id != b.id || a.unknown != b.unknown || a.content.index() != b.content.index())
        return false;
    if (const Path* pa = std::get_if<Path>(&a.content))
        return *pa == std::get<Path>(b.content);
    return sameIds(asGroup(a)->children, asGroup(b)->children);
}

bool sameOwnData(const Layer& a, const Layer& b) {
    return a.id == b.id && a.name == b.name && a.colour == b.colour && a.visible == b.visible &&
           a.locked == b.locked && a.unknown == b.unknown &&
           a.unknownAttributes == b.unknownAttributes && sameIds(a.objects, b.objects);
}

bool sameOwnData(const Sheet& a, const Sheet& b) {
    return a.id == b.id && a.name == b.name && a.size == b.size && a.activeLayer == b.activeLayer &&
           a.unknown == b.unknown && a.rootAttributes == b.rootAttributes &&
           a.wrapperAttributes == b.wrapperAttributes && sameIds(a.layers, b.layers);
}

bool sameOwnData(const Project& a, const Project& b) {
    return a.name == b.name && a.units == b.units && a.defaultSize == b.defaultSize &&
           a.minorVersion == b.minorVersion && a.unknown == b.unknown &&
           a.unknownNext == b.unknownNext && a.unknownManifest == b.unknownManifest &&
           a.extensions == b.extensions && sameIds(a.sheets, b.sheets);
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
    return replaceObjects(project, {{id, {std::move(object)}}});
}

bool replaceObjects(Project& project, const Replacements& by) {
    qsizetype left = by.size();
    std::vector<SheetPtr> sheets = project.sheets;
    for (SheetPtr& sheet : sheets) {
        std::shared_ptr<Sheet> newSheet;
        for (std::size_t l = 0; left > 0 && l < sheet->layers.size(); ++l) {
            auto objects = replacedIn(sheet->layers[l]->objects, by, left);
            if (!objects)
                continue;
            auto layer = std::make_shared<Layer>(*sheet->layers[l]);
            layer->objects = *std::move(objects);
            if (!newSheet)
                newSheet = std::make_shared<Sheet>(*sheet);
            newSheet->layers[l] = std::move(layer);
        }
        if (newSheet)
            sheet = std::move(newSheet);
    }
    if (left > 0)
        return false;
    project.sheets = std::move(sheets);
    return true;
}

bool insertObject(Project& project, const Id& into, std::size_t position, ObjectPtr object) {
    if (!isId(into))
        return false;
    if (kindOf(into) == IdKind::Layer)
        return editLayer(project, into, [&](std::vector<LayerPtr>& layers, std::size_t at) {
            layers[at] = withObjects(
                *layers[at], withInserted(layers[at]->objects, position, std::move(object)));
        });
    const auto place = findObject(project, into);
    const Group* group = place ? asGroup(*place->object) : nullptr;
    if (!group)
        return false;
    return replaceObject(
        project,
        std::make_shared<const Object>(Object{
            place->object->id, Group{withInserted(group->children, position, std::move(object))},
            place->object->unknown}));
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
        return replaceObjects(project, {{id, {}}});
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

    // Only what the two versions do not share, so that the time depends on what changed. An
    // object is looked for among the objects of the layer with the same id: one that went to
    // another layer is not shared.
    PlacedList<SheetPtr> sheets[2];
    PlacedList<LayerPtr> layers[2];
    PlacedList<ObjectPtr> objects[2];
    const Project* const versions[] = {&before, &after};
    for (std::size_t v = 0; v < 2; ++v)
        for (const SheetPtr& sheet : versions[v]->sheets) {
            const std::uint64_t key = idKey(sheet->id);
            sheets[v].push_back({key, 0, sheet});
            for (const LayerPtr& layer : sheet->layers)
                layers[v].push_back({idKey(layer->id), key, layer});
        }
    QHash<std::uint64_t, const Layer*> oldLayers;
    for (const auto& layer : layers[0])
        oldLayers.insert(layer.key, layer.item.get());
    for (const auto& now : layers[1]) {
        const Layer* const was = oldLayers.take(now.key);
        if (!was) {
            addObjects(now.item->objects, now.key, objects[1]);
        } else if (was != now.item.get()) {
            const auto [gone, come] = withoutShared(was->objects, now.item->objects);
            addObjects(gone, now.key, objects[0]);
            addObjects(come, now.key, objects[1]);
        }
    }
    for (auto it = oldLayers.constBegin(); it != oldLayers.constEnd(); ++it)
        addObjects(it.value()->objects, it.key(), objects[0]);
    // l, s, v: the lists of ids are in ASCII order.
    compareItems(layers[0], layers[1], delta.layers, delta);
    compareItems(sheets[0], sheets[1], delta.sheets, delta);
    compareItems(objects[0], objects[1], delta.objects, delta);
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
        children.reserve(group->children.size());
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
        objects.reserve(layer->objects.size());
        for (const ObjectPtr& object : layer->objects)
            if (ObjectPtr built = buildObject(object->id))
                objects.push_back(std::move(built));
            else
                return nullptr;
        if (!recorded && objects == layer->objects)
            return layer;
        return withObjects(*layer, std::move(objects));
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
    ChangedIds ids{delta.created, {}, delta.deleted};
    std::vector<Id> records;
    records.reserve(delta.layers.size() + delta.sheets.size() + delta.objects.size());
    const auto add = [&](const auto& items) {
        for (const auto& item : items)
            records.push_back(item->id);
    };
    add(delta.layers);
    add(delta.sheets);
    add(delta.objects);
    // They mostly are, and looking is cheap.
    for (std::vector<Id>* list : {&ids.created, &records, &ids.deleted})
        if (!std::is_sorted(list->begin(), list->end()))
            std::sort(list->begin(), list->end());
    std::set_difference(records.begin(), records.end(), ids.created.begin(), ids.created.end(),
                        std::back_inserter(ids.changed));
    return ids;
}

} // namespace hobel::doc
