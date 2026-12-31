// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"
#include "doc/selector.h"
#include "geom/compare.h"

#include <QSet>

#include <algorithm>
#include <variant>

namespace hobel::doc::detail {

Error refusal(const char* code, QString message, QString hint, const char* argument) {
    return {QString::fromLatin1(code), std::move(message), std::move(hint),
            QString::fromLatin1(argument)};
}

Command declare(const char* name, const char* summary, Command::Effect effect,
                std::vector<Field> arguments, std::vector<Field> results, CommandHandler run) {
    Command command;
    command.name = QString::fromLatin1(name);
    command.summary = QString::fromLatin1(summary);
    command.effect = effect;
    command.arguments = std::move(arguments);
    command.results = std::move(results);
    command.run = std::move(run);
    return command;
}

namespace {

Error notFound(const char* what, const QString& id, const char* argument) {
    return refusal("not_found",
                   QStringLiteral("There is no %1 %2.").arg(QLatin1String(what), id),
                   QStringLiteral("Read project.info for the ids."), argument);
}

} // namespace

Result<const Sheet*> sheetArgument(const Project& project, const Arguments& arguments,
                                   const char* name) {
    const QString id = arguments.text(name);
    if (const Sheet* sheet = findSheet(project, id))
        return sheet;
    return notFound("sheet", id, name);
}

Result<LayerPlace> layerArgument(const Project& project, const Arguments& arguments,
                                 const char* name) {
    const QString id = arguments.text(name);
    if (const auto place = findLayer(project, id))
        return *place;
    return notFound("layer", id, name);
}

Result<QString> nameArgument(const Arguments& arguments, const char* name) {
    const QString text = arguments.text(name);
    if (text.isEmpty() || text.contains(QChar(u'\0')) || !text.isValidUtf16())
        return refusal("invalid_format",
                       QStringLiteral("A name must not be empty or contain NUL or a lone "
                                      "surrogate."),
                       {}, name);
    return text;
}

Result<std::size_t> positionArgument(const Arguments& arguments, const char* name,
                                     std::size_t count) {
    const qint64 position = arguments.integer(name);
    if (position < 0 || static_cast<std::uint64_t>(position) >= count)
        return refusal("out_of_range",
                       QStringLiteral("The position must be from 0 to %1.").arg(count - 1), {},
                       name);
    return static_cast<std::size_t>(position);
}

QString freeName(const QString& stem, const QStringList& taken) {
    const QSet<QString> names(taken.begin(), taken.end());
    for (qsizetype n = 1;; ++n) {
        const QString name = stem + u' ' + QString::number(n);
        if (!names.contains(name))
            return name;
    }
}

QString colourText(Colour colour) {
    return QStringLiteral("#%1%2%3")
        .arg(colour.red, 2, 16, QChar(u'0'))
        .arg(colour.green, 2, 16, QChar(u'0'))
        .arg(colour.blue, 2, 16, QChar(u'0'))
        .toUpper();
}

Colour colourFrom(const QString& text) {
    const auto part = [&text](qsizetype at) {
        return static_cast<std::uint8_t>(text.mid(at, 2).toUInt(nullptr, 16));
    };
    return {part(1), part(3), part(5)};
}

QJsonArray sizeJson(Size size) { return QJsonArray{size.width, size.height}; }

Size sizeArgument(const Arguments& arguments, const char* name) {
    const geom::Vec2 pair = arguments.pair(name);
    return {pair.x, pair.y};
}

Field sizeField(const char* name, const char* summary) {
    return Field::of(ValueType::Size, name, summary).mm().above(0.0).upTo(kLargestDimension);
}

Result<LayerPtr> newLayer(CommandContext& context, QString name, Colour colour) {
    const auto id = context.newId(IdKind::Layer);
    if (!id)
        return id.error();
    Layer layer;
    layer.id = id.value();
    layer.name = std::move(name);
    layer.colour = colour;
    return LayerPtr(std::make_shared<const Layer>(std::move(layer)));
}

Field objectsField() {
    return Field::of(ValueType::Selector, "objects",
                     "Which objects: ids, selected, or filters such as \"layer=Cut closed "
                     "size<10\".")
        .require();
}

Result<std::vector<ObjectPlace>> chosenObjects(const CommandContext& context,
                                               const Arguments& arguments, const char* name) {
    const QString argument = QString::fromLatin1(name);
    const auto selector = parseSelector(arguments.text(name), argument);
    if (!selector)
        return selector.error();
    return resolve(context.project(), selector.value(), context.selection(), argument);
}

std::vector<Field> withPaging(std::vector<Field> arguments) {
    arguments.push_back(
        Field::integer("offset", "Where the page starts, counted from 0.").from(0).orElse(0));
    arguments.push_back(Field::integer("limit", "The most items on the page.")
                            .from(1)
                            .upTo(double(kMostPerPage))
                            .orElse(kMostPerPage));
    return arguments;
}

std::vector<Field> pageResults(Field items) {
    return {Field::integer("total", "How many there are in all.").require(),
            Field::integer("offset", "Where this page starts.").require(),
            std::move(items).many().require()};
}

Result<Page> pageOf(const Arguments& arguments, std::size_t total) {
    const auto offset = std::size_t(arguments.integer("offset"));
    if (offset > total)
        return refusal(
            "out_of_range",
            QStringLiteral("The offset is %1, but there are only %2.").arg(offset).arg(total),
            QStringLiteral("Start again from offset 0."), "offset");
    const auto limit = std::size_t(arguments.integer("limit"));
    return Page{offset, offset + std::min(limit, total - offset)};
}

QJsonObject pageJson(const Page& page, std::size_t total, const char* name, QJsonArray items) {
    return {{QStringLiteral("total"), qint64(total)},
            {QStringLiteral("offset"), qint64(page.begin)},
            {QString::fromLatin1(name), items}};
}

Result<ObjectPtr> copyWithNewIds(CommandContext& context, const Object& object) {
    const auto id = context.newId(IdKind::Object);
    if (!id)
        return id.error();
    Object copy = object;
    copy.id = id.value();
    if (const auto* group = std::get_if<Group>(&object.content)) {
        Group children;
        children.children.reserve(group->children.size());
        for (const ObjectPtr& child : group->children) {
            auto copied = copyWithNewIds(context, *child);
            if (!copied)
                return copied.error();
            children.children.push_back(std::move(copied).value());
        }
        copy.content = std::move(children);
    }
    return ObjectPtr(std::make_shared<const Object>(std::move(copy)));
}

Totals totals(const Object& object) {
    Totals all{1, 0};
    if (const auto* group = std::get_if<Group>(&object.content)) {
        for (const ObjectPtr& child : group->children) {
            const Totals more = totals(*child);
            all.objects += more.objects;
            all.segments += more.segments;
        }
        return all;
    }
    const Path& path = std::get<Path>(object.content);
    for (const geom::Contour& contour : path.contours)
        all.segments += std::int64_t(contour.segments().size());
    if (const auto* text = std::get_if<CurveTextShape>(&path.live))
        all.segments += std::int64_t(text->curve.segments().size());
    return all;
}

Totals totals(const Project& project) {
    Totals all;
    for (const SheetPtr& sheet : project.sheets)
        for (const LayerPtr& layer : sheet->layers)
            for (const ObjectPtr& object : layer->objects) {
                const Totals more = totals(*object);
                all.objects += more.objects;
                all.segments += more.segments;
            }
    return all;
}

bool isPast(ProjectLimit limit, Totals were, Totals all) {
    switch (limit) {
    case ProjectLimit::Objects:
        return all.objects > kMostObjects && all.objects > were.objects;
    case ProjectLimit::Segments:
        return all.segments > kMostSegments && all.segments > were.segments;
    }
    return false;
}

Error pastLimit(ProjectLimit limit, Totals all, const char* argument) {
    const bool isObjects = limit == ProjectLimit::Objects;
    Error error =
        refusal("out_of_range",
                QStringLiteral("This would make %1 %2 in the project, more than %3.")
                    .arg(isObjects ? all.objects : all.segments)
                    .arg(isObjects ? QStringLiteral("objects") : QStringLiteral("segments"))
                    .arg(isObjects ? std::int64_t(kMostObjects) : std::int64_t(kMostSegments)),
                QStringLiteral("Make less at once, or delete some objects first."), argument);
    error.limit = limit;
    return error;
}

Result<bool> withinLimits(Totals were, Totals all, const char* argument) {
    for (const ProjectLimit limit : {ProjectLimit::Objects, ProjectLimit::Segments})
        if (isPast(limit, were, all))
            return pastLimit(limit, all, argument);
    return true;
}

QString storableName(const QString& name) {
    QString clean;
    clean.reserve(name.size());
    for (qsizetype i = 0; i < name.size(); ++i) {
        const QChar c = name[i];
        if (c.isHighSurrogate() && i + 1 < name.size() && name[i + 1].isLowSurrogate()) {
            clean += c;
            clean += name[++i];
        } else {
            clean += c.isSurrogate() || c.isNull() ? QChar(QChar::ReplacementCharacter) : c;
        }
    }
    return clean;
}

QHash<QString, std::size_t> layersByName(const Sheet& sheet) {
    QHash<QString, std::size_t> all;
    for (std::size_t i = 0; i < sheet.layers.size(); ++i)
        all.insert(sheet.layers[i]->name, i);
    return all;
}
Result<bool> roomForLayers(const Project& project, std::int64_t added, const char* argument) {
    std::int64_t all = added;
    for (const auto& sheet : project.sheets)
        all += std::int64_t(sheet->layers.size());
    if (added > 0 && all > kMostLayers)
        return refusal("out_of_range",
                       QStringLiteral("This would make %1 layers in the project, more than %2.")
                           .arg(all)
                           .arg(kMostLayers),
                       QStringLiteral("Put what is in the file on fewer layers first."), argument);
    return true;
}

Result<bool> roomFor(const Project& project, Totals made, const char* argument) {
    const Totals now = totals(project);
    return withinLimits(now, {now.objects + made.objects, now.segments + made.segments}, argument);
}

int groupDepth(const Object& object) {
    const auto* group = std::get_if<Group>(&object.content);
    if (!group)
        return 0;
    int deepest = 0;
    for (const ObjectPtr& child : group->children)
        deepest = std::max(deepest, groupDepth(*child));
    return deepest + 1;
}

QJsonArray noteList(const std::vector<ImportNote>& notes) {
    QJsonArray all;
    for (std::size_t i = 0; i < std::min(notes.size(), std::size_t(kMostPerPage)); ++i)
        all.append(QJsonObject{{QStringLiteral("code"), notes[i].code},
                               {QStringLiteral("what"), notes[i].what},
                               {QStringLiteral("count"), notes[i].count},
                               {QStringLiteral("message"), notes[i].message}});
    return all;
}

Result<ObjectPlace> namedPath(const Project& project, const Arguments& arguments) {
    const Id id = arguments.text("object");
    auto place = findObject(project, id);
    if (!place)
        return refusal("not_found", QStringLiteral("There is no object %1.").arg(id), {}, "object");
    if (std::holds_alternative<Group>(place->object->content))
        return refusal("not_a_path", QStringLiteral("Object %1 is a group.").arg(id),
                       QStringLiteral("Name a path in it; query.children lists them."), "object");
    return std::move(*place);
}

Result<ObjectPlace> editablePath(const Project& project, const Arguments& arguments) {
    auto place = namedPath(project, arguments);
    if (place && place.value().layer->locked)
        return refusal("locked",
                       QStringLiteral("Object %1 is on the locked layer %2, so it cannot change.")
                           .arg(place.value().object->id, place.value().layer->id),
                       QStringLiteral("Unlock the layer with layer.lock."), "object");
    return place;
}

const std::vector<geom::Contour>& contoursOf(const Object& path) {
    return std::get<Path>(path.content).contours;
}

QJsonArray json(geom::Vec2 p) {
    return {p.x, p.y};
}

void eachPath(const Object& object, const std::function<void(const Object&, const Path&)>& visit) {
    if (const auto* group = std::get_if<Group>(&object.content)) {
        for (const ObjectPtr& child : group->children)
            eachPath(*child, visit);
    } else {
        visit(object, std::get<Path>(object.content));
    }
}

const Layer* ownLayer(const Sheet& sheet, QLatin1StringView name) {
    const auto found =
        std::ranges::find_if(sheet.layers, [&](const LayerPtr& l) { return l->name == name; });
    return found == sheet.layers.end() ? nullptr : found->get();
}

bool isChopLine(const Object& object) {
    const Path* path = std::get_if<Path>(&object.content);
    return path && std::holds_alternative<std::monostate>(path->live) &&
           path->contours.size() == 1 && !path->contours.front().closed() &&
           std::ranges::all_of(path->contours.front().segments(), [](const geom::Segment& s) {
               return s.kind() == geom::Segment::Kind::Line;
           });
}

bool isLeftoverLine(const Object& object) {
    if (!isChopLine(object))
        return false;
    const auto& segments = std::get<Path>(object.content).contours.front().segments();
    const auto isLevel = [](const geom::Segment& s) {
        return geom::isSame(s.start().y, s.end().y);
    };
    const auto isUpright = [](const geom::Segment& s) {
        return geom::isSame(s.start().x, s.end().x);
    };
    return segments.size() <= 2 &&
           std::ranges::all_of(
               segments, [&](const geom::Segment& s) { return isLevel(s) != isUpright(s); }) &&
           (segments.size() == 1 || isLevel(segments[0]) != isLevel(segments[1]));
}

} // namespace hobel::doc::detail
