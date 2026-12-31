// SPDX-License-Identifier: EUPL-1.2
#include "doc/selector.h"

#include "geom/tolerance.h"

#include <QSet>
#include <QStringList>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace hobel::doc {

namespace {

using Limit = Selector::Limit;

constexpr std::array<std::pair<ObjectKind, const char*>, 10> kKindNames{{
    {ObjectKind::Path, "path"},
    {ObjectKind::Group, "group"},
    {ObjectKind::Rectangle, "rectangle"},
    {ObjectKind::Ellipse, "ellipse"},
    {ObjectKind::Circle, "circle"},
    {ObjectKind::Polygon, "polygon"},
    {ObjectKind::Star, "star"},
    {ObjectKind::Text, "text"},
    {ObjectKind::CurveText, "curvetext"},
    {ObjectKind::Unknown, "unknown"},
}};

constexpr std::array<std::pair<Limit::Measure, const char*>, 3> kMeasureNames{{
    {Limit::Measure::Width, "width"},
    {Limit::Measure::Height, "height"},
    {Limit::Measure::Size, "size"},
}};

// Longer operators first, so that "<=" is not read as "<".
constexpr std::array<std::pair<Limit::Compare, const char*>, 4> kCompareNames{{
    {Limit::Compare::AtMost, "<="},
    {Limit::Compare::AtLeast, ">="},
    {Limit::Compare::Less, "<"},
    {Limit::Compare::More, ">"},
}};

const char* const kGrammarHint =
    "Terms are ids, all, selected, open, closed, sheet=, layer=, kind=, inside=x0,y0,x1,y1 "
    "and width, height or size with <, <=, > or >=, separated by spaces.";

bool separator(QChar c) {
    return c == u' ' || c == u'\t';
}

Error badTerm(const QString& term, const QString& problem, const QString& argument,
              const QString& hint = QString::fromLatin1(kGrammarHint)) {
    return Error{QStringLiteral("invalid_format"),
                 QStringLiteral("In the selector, \"%1\" %2.").arg(term, problem), hint, argument};
}

template <typename T> void addOnce(std::vector<T>& list, T item) {
    if (std::find(list.begin(), list.end(), item) == list.end())
        list.push_back(std::move(item));
}

// One term split at its operator. The value is decoded if it was quoted.
struct Term {
    QString text; // as written, for messages
    QString key;
    QString op; // empty for a bare word
    QString value;
    bool quoted = false;
};

// Whether a term is a reference to a batch step, or its value is.
bool refers(const Term& term) {
    const bool place = term.op.isEmpty()
                           ? term.key.isEmpty()
                           : term.op == u"=" && (term.key == u"sheet" || term.key == u"layer");
    return place && !term.quoted && term.value.startsWith(u'$');
}

// Reads the term starting at `at` and moves `at` past it.
Result<Term> readTerm(const QString& text, qsizetype& at, const QString& argument) {
    const qsizetype start = at;
    Term term;
    while (at < text.size() && (text[at].isLetterOrNumber() || text[at] == u'_'))
        term.key += text[at++];
    for (const char* op : {"<=", ">=", "=", "<", ">"}) {
        const QLatin1StringView name(op);
        if (text.mid(at, name.size()) == name) {
            term.op = name;
            at += name.size();
            break;
        }
    }
    const auto rest = [&] {
        qsizetype end = at;
        while (end < text.size() && !separator(text[end]))
            ++end;
        return text.mid(start, end - start);
    };
    if (!term.op.isEmpty() && at < text.size() && text[at] == u'"') {
        term.quoted = true;
        ++at;
        bool closed = false;
        while (at < text.size()) {
            const QChar c = text[at++];
            if (c == u'"') {
                closed = true;
                break;
            }
            if (c == u'\\') {
                if (at == text.size() || (text[at] != u'"' && text[at] != u'\\'))
                    return badTerm(rest(),
                                   QStringLiteral("has a backslash that is not before \" "
                                                  "or \\"),
                                   argument);
                term.value += text[at++];
            } else {
                term.value += c;
            }
        }
        if (!closed)
            return badTerm(text.mid(start), QStringLiteral("has no closing quote"), argument);
    } else {
        while (at < text.size() && !separator(text[at])) {
            if (text[at] == u'"')
                return badTerm(rest(), QStringLiteral("has a quote in the wrong place"), argument);
            term.value += text[at++];
        }
    }
    term.text = text.mid(start, at - start);
    if (at < text.size() && !separator(text[at])) {
        const QString all = rest();
        return badTerm(all, QStringLiteral("goes on after its closing quote"), argument);
    }
    // A term without a key is either a bare word with a tail or has no known key.
    if (term.op.isEmpty() && !term.value.isEmpty() && !refers(term))
        return badTerm(term.text, QStringLiteral("is not a term"), argument);
    return term;
}

// A number in C syntax: no locale, no infinity or NaN.
std::optional<double> number(const QString& text) {
    bool ok = false;
    const double value = text.toDouble(&ok);
    if (!ok || !std::isfinite(value) || text.trimmed() != text)
        return std::nullopt;
    return value;
}

QString numberText(double value) {
    return QString::number(value, 'g', 17);
}

QString valueText(const QString& value, bool quote = false) {
    // Unquoted, a $ at the start would make it a reference.
    if (!quote && !value.isEmpty() && !value.startsWith(u'$') && !value.contains(u'"') &&
        !value.contains(u' ') && !value.contains(u'\t'))
        return value;
    QString quoted = QStringLiteral("\"");
    for (const QChar c : value) {
        if (c == u'"' || c == u'\\')
            quoted += u'\\';
        quoted += c;
    }
    return quoted + u'"';
}

Error notFound(const QString& message, const QString& argument) {
    return Error{QStringLiteral("not_found"), message,
                 QStringLiteral("Read project.info for the sheets and layers, and query.find for "
                                "the objects."),
                 argument};
}

// Every top-level object in document order.
template <typename Visit> void eachTopLevel(const Project& project, Visit visit) {
    for (const SheetPtr& sheet : project.sheets)
        for (const LayerPtr& layer : sheet->layers)
            for (std::size_t i = 0; i < layer->objects.size(); ++i)
                visit(ObjectPlace{sheet.get(), layer.get(), nullptr, layer->objects[i], i});
}

// A size is a difference of coordinates, so one of 6.35 may be 6.3499999999999996 or a little more
// depending on the place. Whatever is so near to the limit counts as exactly at it.
bool holds(const Limit& limit, const geom::Bounds& bounds) {
    constexpr double kSlack = geom::tol::kSamePoint;
    const double measured = limit.measure == Limit::Measure::Width ? bounds.width()
                            : limit.measure == Limit::Measure::Height
                                ? bounds.height()
                                : std::max(bounds.width(), bounds.height());
    switch (limit.compare) {
    case Limit::Compare::Less:
        return measured < limit.value - kSlack;
    case Limit::Compare::AtMost:
        return measured <= limit.value + kSlack;
    case Limit::Compare::More:
        return measured > limit.value + kSlack;
    case Limit::Compare::AtLeast:
        break;
    }
    return measured >= limit.value - kSlack;
}

bool inside(const geom::Bounds& bounds, const geom::Bounds& box) {
    const double slack = geom::tol::kSamePoint;
    return !bounds.empty() && bounds.min.x >= box.min.x - slack &&
           bounds.min.y >= box.min.y - slack && bounds.max.x <= box.max.x + slack &&
           bounds.max.y <= box.max.y + slack;
}

} // namespace

Result<std::vector<SelectorReference>> selectorReferences(const QString& text,
                                                          const QString& argument) {
    std::vector<SelectorReference> found;
    qsizetype at = 0;
    while (true) {
        while (at < text.size() && separator(text[at]))
            ++at;
        if (at == text.size())
            return found;
        const auto read = readTerm(text, at, argument);
        if (!read)
            return read.error();
        const Term& term = read.value();
        if (!refers(term))
            continue;
        // An unquoted value is as written and ends the term.
        SelectorReference reference{at - term.value.size(), term.value.size(), std::nullopt};
        if (!term.key.isEmpty())
            reference.kind = term.key == u"sheet" ? IdKind::Sheet : IdKind::Layer;
        found.push_back(reference);
    }
}

Result<Selector> parseSelector(const QString& text, const QString& argument) {
    Selector selector;
    QSet<Id> ids; // a reference to a list can make a selector with very many
    bool all = false;
    bool any = false;
    qsizetype at = 0;
    while (true) {
        while (at < text.size() && separator(text[at]))
            ++at;
        if (at == text.size())
            break;
        const auto read = readTerm(text, at, argument);
        if (!read)
            return read.error();
        const Term& term = read.value();
        any = true;
        const QString& key = term.key;
        if (refers(term))
            return badTerm(term.text, QStringLiteral("refers to a batch step"), argument,
                           key.isEmpty()
                               ? QStringLiteral("Only a step of a batch can do that. Give the id.")
                               : QStringLiteral("Only a step of a batch can do that. Write %1=%2 "
                                                "for the one with that name.")
                                     .arg(key, valueText(term.value)));
        if (term.op.isEmpty()) {
            if (key == u"all")
                all = true;
            else if (key == u"selected")
                selector.selected = true;
            else if (key == u"open")
                selector.open = true;
            else if (key == u"closed")
                selector.closed = true;
            else if (isId(key) && kindOf(key) == IdKind::Object) {
                if (!ids.contains(key)) {
                    ids.insert(key);
                    selector.ids.push_back(key);
                }
            }
            // Only the key of the id's own kind: layer=s2 would be the layer named
            // s2, which may be an unrelated layer (M1-17).
            else if (isId(key) && kindOf(key) == IdKind::Sheet)
                return badTerm(term.text, QStringLiteral("is a sheet id"), argument,
                               QStringLiteral("Write sheet=%1 for the objects on it.").arg(key));
            else if (isId(key))
                return badTerm(term.text, QStringLiteral("is a layer id"), argument,
                               QStringLiteral("Write layer=%1 for the objects on it.").arg(key));
            else
                return badTerm(term.text, QStringLiteral("is not a term"), argument);
            continue;
        }
        if (key == u"sheet" || key == u"layer") {
            if (term.op != u"=")
                return badTerm(term.text, QStringLiteral("needs ="), argument);
            if (term.value.isEmpty())
                return badTerm(term.text, QStringLiteral("has no name"), argument);
            const IdKind kind = key == u"sheet" ? IdKind::Sheet : IdKind::Layer;
            const bool byId = !term.quoted && isId(term.value) && kindOf(term.value) == kind;
            addOnce(key == u"sheet" ? selector.sheets : selector.layers,
                    SheetOrLayer{term.value, byId});
            continue;
        }
        if (term.quoted)
            return badTerm(term.text, QStringLiteral("has a quoted value, which only names take"),
                           argument);
        if (key == u"kind") {
            const auto found = std::find_if(kKindNames.begin(), kKindNames.end(), [&](auto& k) {
                return term.value == QLatin1StringView(k.second);
            });
            if (term.op != u"=" || found == kKindNames.end())
                return badTerm(term.text, QStringLiteral("is not a kind"), argument,
                               QStringLiteral("The kinds are path, group, rectangle, ellipse, "
                                              "circle, polygon, star, text, curvetext and "
                                              "unknown."));
            addOnce(selector.kinds, found->first);
            continue;
        }
        if (key == u"inside") {
            const QStringList parts = term.value.split(u',');
            std::array<double, 4> v{};
            bool ok = term.op == u"=" && parts.size() == 4;
            for (std::size_t i = 0; ok && i < 4; ++i) {
                const auto n = number(parts[static_cast<qsizetype>(i)]);
                ok = n.has_value();
                if (ok)
                    v[i] = *n;
            }
            if (!ok)
                return badTerm(term.text, QStringLiteral("is not a box"), argument,
                               QStringLiteral("Write inside=x0,y0,x1,y1 with two opposite "
                                              "corners in mm."));
            geom::Bounds box;
            box.include(geom::Vec2{v[0], v[1]});
            box.include(geom::Vec2{v[2], v[3]});
            addOnce(selector.boxes, box);
            continue;
        }
        const auto measure = std::find_if(kMeasureNames.begin(), kMeasureNames.end(), [&](auto& m) {
            return key == QLatin1StringView(m.second);
        });
        if (measure == kMeasureNames.end())
            return badTerm(term.text, QStringLiteral("is not a term"), argument);
        const auto compare = std::find_if(kCompareNames.begin(), kCompareNames.end(), [&](auto& c) {
            return term.op == QLatin1StringView(c.second);
        });
        const auto value = number(term.value);
        if (compare == kCompareNames.end() || !value)
            return badTerm(term.text, QStringLiteral("is not a comparison"), argument,
                           QStringLiteral("Write for example %1<10 or %1>=2.5, in mm.").arg(key));
        addOnce(selector.limits, Limit{measure->first, compare->first, *value});
    }
    if (!any)
        return Error{QStringLiteral("invalid_format"), QStringLiteral("The selector is empty."),
                     QStringLiteral("Write all for every object."), argument};
    if (all && (selector.selected || !selector.ids.empty()))
        return badTerm(QStringLiteral("all"), QStringLiteral("cannot go with ids or selected"),
                       argument,
                       QStringLiteral("Ids and selected choose the objects themselves; leave out "
                                      "all."));
    return selector;
}

QString selectorText(const Selector& selector) {
    QStringList terms;
    for (const Id& id : selector.ids)
        terms << id;
    if (selector.selected)
        terms << QStringLiteral("selected");
    // A name spelled like an id of its kind must be quoted, or it would read as the id.
    const auto place = [](const SheetOrLayer& item, IdKind kind) {
        if (item.isId)
            return item.text;
        return valueText(item.text, isId(item.text) && kindOf(item.text) == kind);
    };
    for (const SheetOrLayer& sheet : selector.sheets)
        terms << QStringLiteral("sheet=") + place(sheet, IdKind::Sheet);
    for (const SheetOrLayer& layer : selector.layers)
        terms << QStringLiteral("layer=") + place(layer, IdKind::Layer);
    for (const ObjectKind kind : selector.kinds)
        terms << QStringLiteral("kind=") + kindName(kind);
    if (selector.open)
        terms << QStringLiteral("open");
    if (selector.closed)
        terms << QStringLiteral("closed");
    for (const Limit& limit : selector.limits) {
        QString term;
        for (const auto& [m, name] : kMeasureNames)
            if (m == limit.measure)
                term = QLatin1StringView(name);
        for (const auto& [c, name] : kCompareNames)
            if (c == limit.compare)
                term += QLatin1StringView(name);
        terms << term + numberText(limit.value);
    }
    for (const geom::Bounds& box : selector.boxes)
        terms << QStringLiteral("inside=%1,%2,%3,%4")
                     .arg(numberText(box.min.x), numberText(box.min.y), numberText(box.max.x),
                          numberText(box.max.y));
    return terms.isEmpty() ? QStringLiteral("all") : terms.join(u' ');
}

bool isKind(const Object& object, ObjectKind kind) {
    if (std::holds_alternative<Group>(object.content))
        return kind == ObjectKind::Group;
    const Live& live = std::get<Path>(object.content).live;
    if (const auto* unknown = std::get_if<UnknownShape>(&live)) {
        // A known kind with a value of a newer version is still what its name says.
        const bool known = unknown->kind == u"rectangle" || unknown->kind == u"ellipse" ||
                           unknown->kind == u"polygon" || unknown->kind == u"star" ||
                           unknown->kind == u"text" || unknown->kind == u"curvetext";
        return known ? kindName(kind) == unknown->kind : kind == ObjectKind::Unknown;
    }
    switch (kind) {
    case ObjectKind::Path:
        return std::holds_alternative<std::monostate>(live);
    case ObjectKind::Group:
        return false;
    case ObjectKind::Rectangle:
        return std::holds_alternative<RectangleShape>(live);
    case ObjectKind::Ellipse:
        return std::holds_alternative<EllipseShape>(live);
    case ObjectKind::Circle: {
        const auto* ellipse = std::get_if<EllipseShape>(&live);
        return ellipse && ellipse->isRound();
    }
    case ObjectKind::Polygon:
        return std::holds_alternative<PolygonShape>(live);
    case ObjectKind::Star:
        return std::holds_alternative<StarShape>(live);
    case ObjectKind::Text:
        return std::holds_alternative<TextShape>(live);
    case ObjectKind::CurveText:
        return std::holds_alternative<CurveTextShape>(live);
    case ObjectKind::Unknown:
        break;
    }
    return false;
}

ObjectKind objectKind(const Object& object) {
    // Circle before ellipse: the first kind that holds is the most specific.
    for (const ObjectKind kind : {ObjectKind::Group, ObjectKind::Path, ObjectKind::Rectangle,
                                  ObjectKind::Circle, ObjectKind::Ellipse, ObjectKind::Polygon,
                                  ObjectKind::Star, ObjectKind::Text, ObjectKind::CurveText})
        if (isKind(object, kind))
            return kind;
    return ObjectKind::Unknown;
}

QString kindName(ObjectKind kind) {
    for (const auto& [k, name] : kKindNames)
        if (k == kind)
            return QLatin1StringView(name).toString();
    return {};
}

geom::Bounds objectBounds(const Object& object) {
    geom::Bounds bounds;
    if (const auto* group = std::get_if<Group>(&object.content)) {
        for (const ObjectPtr& child : group->children)
            bounds.include(objectBounds(*child));
    } else {
        for (const geom::Contour& contour : std::get<Path>(object.content).contours)
            bounds.include(contour.bounds());
    }
    return bounds;
}

bool hasOpenContour(const Object& object) {
    if (const auto* group = std::get_if<Group>(&object.content))
        return std::any_of(group->children.begin(), group->children.end(),
                           [](const ObjectPtr& child) { return hasOpenContour(*child); });
    const auto& contours = std::get<Path>(object.content).contours;
    return std::any_of(contours.begin(), contours.end(),
                       [](const geom::Contour& c) { return !c.closed(); });
}

Result<std::vector<ObjectPlace>> resolve(const Project& project, const Selector& selector,
                                         const std::vector<Id>* selection,
                                         const QString& argument) {
    if (selector.selected && !selection)
        return Error{QStringLiteral("no_gui"),
                     QStringLiteral("selected needs a window: there is no GUI selection."),
                     QStringLiteral("Name the objects by id or by filters instead."), argument};

    // The starting set, if the selector names objects itself.
    const bool named = selector.selected || !selector.ids.empty();
    QSet<Id> wanted(selector.ids.begin(), selector.ids.end());
    if (!selector.ids.empty()) {
        // One walk for all ids, since looking for each on its own takes too long for many.
        QSet<Id> found;
        eachTopLevel(project, [&](const ObjectPlace& place) {
            if (wanted.contains(place.object->id))
                found.insert(place.object->id);
        });
        for (const Id& id : selector.ids) {
            if (found.contains(id))
                continue;
            const auto place = findObject(project, id);
            if (!place)
                return notFound(QStringLiteral("There is no object %1.").arg(id), argument);
            return Error{
                QStringLiteral("not_top_level"),
                QStringLiteral("The object %1 is inside the group %2.").arg(id, place->group->id),
                QStringLiteral("Select the group, or ungroup it first."), argument};
        }
    }
    // The selection is a snapshot from before a batch. An earlier step may have
    // deleted or grouped one of its objects, which is not an error in the selector:
    // only top-level objects are visited below, so such ids match nothing.
    if (selector.selected)
        for (const Id& id : *selection)
            wanted.insert(id);

    const auto matches = [](const auto& item, const SheetOrLayer& target) {
        return target.isId ? item.id == target.text : item.name == target.text;
    };
    const auto missing = [&argument](const char* what, const SheetOrLayer& target) {
        return notFound(
            target.isId
                ? QStringLiteral("There is no %1 %2.").arg(QLatin1StringView(what), target.text)
                : QStringLiteral("There is no %1 named \"%2\".")
                      .arg(QLatin1StringView(what), target.text),
            argument);
    };
    QSet<const Sheet*> sheets;
    for (const SheetOrLayer& target : selector.sheets) {
        bool found = false;
        for (const SheetPtr& sheet : project.sheets)
            if (matches(*sheet, target)) {
                sheets.insert(sheet.get());
                found = true;
            }
        if (!found)
            return missing("sheet", target);
    }
    QSet<const Layer*> layers;
    for (const SheetOrLayer& target : selector.layers) {
        bool found = false;
        for (const SheetPtr& sheet : project.sheets)
            for (const LayerPtr& layer : sheet->layers)
                if (matches(*layer, target)) {
                    layers.insert(layer.get());
                    found = true;
                }
        if (!found)
            return missing("layer", target);
    }

    const bool measures = !selector.limits.empty() || !selector.boxes.empty();
    std::vector<ObjectPlace> chosen;
    eachTopLevel(project, [&](ObjectPlace place) {
        const Object& object = *place.object;
        if (named && !wanted.contains(object.id))
            return;
        if (!sheets.isEmpty() && !sheets.contains(place.sheet))
            return;
        if (!layers.isEmpty() && !layers.contains(place.layer))
            return;
        if (!selector.kinds.empty() &&
            std::none_of(selector.kinds.begin(), selector.kinds.end(),
                         [&](ObjectKind kind) { return isKind(object, kind); }))
            return;
        if (selector.open || selector.closed) {
            const bool open = hasOpenContour(object);
            if ((selector.open && !open) || (selector.closed && open))
                return;
        }
        if (measures) {
            const geom::Bounds bounds = objectBounds(object);
            for (const Limit& limit : selector.limits)
                if (!holds(limit, bounds))
                    return;
            for (const geom::Bounds& box : selector.boxes)
                if (!inside(bounds, box))
                    return;
        }
        chosen.push_back(std::move(place));
    });
    return chosen;
}

} // namespace hobel::doc
