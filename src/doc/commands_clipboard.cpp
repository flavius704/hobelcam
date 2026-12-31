// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"
#include "doc/pasted.h"
#include "geom/bounds.h"
#include "geom/same_outline.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <utility>

namespace hobel::doc::detail {

namespace {

using geom::Vec2;

// How many objects are handled between two questions whether the command goes on.
constexpr std::int64_t kObjectsAtATime = 4096;

Result<Sheet> copiedPart(const CommandContext& context, const Arguments& arguments) {
    const auto places = chosenObjects(context, arguments);
    if (!places)
        return places.error();
    if (places.value().empty())
        return refusal("not_found", QStringLiteral("The selector names no objects."), {},
                       "objects");
    return chosenPart(context, arguments, *places.value().front().sheet);
}

Result<QJsonObject> copy(const CommandContext& context, const Arguments& arguments,
                         const ClipParts& parts) {
    const auto part = copiedPart(context, arguments);
    if (!part)
        return part.error();
    if (!context.goesOn(std::nullopt, QStringLiteral("Copying the objects")))
        return CommandContext::cancelled();
    const auto svg = parts.write(part.value());
    if (!svg)
        return svg.error();
    qint64 total = 0;
    for (const LayerPtr& layer : part.value().layers)
        total += qint64(layer->objects.size());
    QJsonObject result{{QStringLiteral("total"), total}};
    if (arguments.has("file")) {
        if (const auto written = parts.files(context, svg.value(), {arguments.text("file"), false});
            !written)
            return written.error();
    } else {
        result.insert(QStringLiteral("svg"), QString::fromUtf8(svg.value()));
    }
    return result;
}

Result<QJsonObject> cut(CommandContext& context, const Arguments& arguments,
                        const ClipParts& parts) {
    const auto places = editableObjects(context, arguments);
    if (!places)
        return places.error();
    auto result = copy(context, arguments, parts);
    if (!result)
        return result;
    Replacements none;
    for (const ObjectPlace& place : places.value())
        none.insert(place.object->id, {});
    replaceObjects(context.project(), none);
    return result;
}

// ---- Paste

// Makes ordinary paths of those live objects that another program changed, since the next edit
// would bring back what their parameters say.
class Checker {
public:
    Checker(const CommandContext& context, const ClipParts& parts, Pasted& pasted,
            std::int64_t total)
        : m_context(context), m_parts(parts), m_pasted(pasted), m_total(total) {}

    Result<bool> run() {
        for (PastedLayer& layer : m_pasted.layers)
            for (ObjectPtr& object : layer.layer.objects)
                if (const auto done = check(object); !done)
                    return done;
        return true;
    }

private:
    Result<bool> check(ObjectPtr& object) {
        if (++m_done % kObjectsAtATime == 0 && !goesOn())
            return CommandContext::cancelled();
        if (const auto* group = std::get_if<Group>(&object->content)) {
            Group checked = *group;
            for (ObjectPtr& child : checked.children)
                if (const auto done = check(child); !done)
                    return done;
            if (checked.children != group->children)
                object = std::make_shared<const Object>(
                    Object{object->id, std::move(checked), object->unknown});
            return true;
        }
        const Path& path = std::get<Path>(object->content);
        if (std::holds_alternative<std::monostate>(path.live) ||
            m_pasted.unchanged.contains(object->id))
            return true;
        const auto fits = isAsItsParameters(path);
        if (!fits)
            return fits.error();
        // Without a check nobody knows. Then it stays, as when a project is opened.
        if (fits.value().value_or(!m_pasted.changed.contains(object->id)))
            return true;
        Path plain;
        plain.contours = path.contours;
        object =
            std::make_shared<const Object>(Object{object->id, std::move(plain), object->unknown});
        ++m_pasted.wasLive;
        return true;
    }

    // Nothing if that cannot be known here, for example because a font is missing. An error only
    // if the command is cancelled.
    Result<std::optional<bool>> isAsItsParameters(const Path& path) {
        if (const auto outline = outlineOf(path.live, path.matrix))
            return std::optional(geom::isSameOutline(path.contours, {*outline}));
        const auto text = textOutline(m_context, path, m_parts.outliner, m_parts.curveOutliner);
        if (!goesOn())
            return CommandContext::cancelled();
        return text ? std::optional(geom::isSameOutline(path.contours, text.value()))
                    : std::nullopt;
    }

    bool goesOn() const {
        return m_context.goesOn(double(std::min(m_done, m_total)) / double(m_total),
                                QStringLiteral("Checking the objects"));
    }

    const CommandContext& m_context;
    const ClipParts& m_parts;
    Pasted& m_pasted;
    std::int64_t m_total; // more than 0
    std::int64_t m_done = 0;
};

Error lockedLayer(const Layer& layer, const char* argument) {
    return refusal("locked",
                   QStringLiteral("Layer %1, \"%2\", is locked, and something would be pasted "
                                  "on it. Nothing was pasted.")
                       .arg(layer.id, layer.name),
                   QStringLiteral("Unlock it with layer.lock, or choose another layer."), argument);
}

geom::Bounds boundsOf(const Pasted& pasted) {
    geom::Bounds all;
    for (const PastedLayer& layer : pasted.layers)
        for (const ObjectPtr& object : layer.layer.objects)
            eachPath(*object, [&](const Object&, const Path& path) {
                for (const geom::Contour& contour : path.contours)
                    all.include(contour.bounds());
            });
    return all;
}

// Where the objects of one layer go.
struct Target {
    std::optional<std::size_t> place; // on the sheet before, or a new layer
    PastedLayer* from = nullptr;
};

Result<QJsonObject> paste(CommandContext& context, const Arguments& arguments,
                          const ClipParts& parts) {
    const auto on = layerArgument(context.project(), arguments, "on");
    if (!on)
        return on.error();
    const Sheet& before = *on.value().sheet;
    const Layer& active = *on.value().layer;
    const auto placeIn = [](const auto& all, const Id& id) {
        return std::size_t(std::ranges::find(all, id, [](const auto& item) { return item->id; }) -
                           all.begin());
    };
    const std::size_t sheetIndex = placeIn(context.project().sheets, before.id);
    const std::size_t activeIndex = placeIn(before.layers, active.id);

    if (arguments.has("svg") == arguments.has("file"))
        return refusal(arguments.has("svg") ? "conflicting_arguments" : "missing_argument",
                       QStringLiteral("Give either svg or file."), {}, "svg");
    const char* const source = arguments.has("svg") ? "svg" : "file";
    const bool toItsLayers = arguments.boolean("to_its_layers");
    if (!toItsLayers && active.locked)
        return lockedLayer(active, "on");
    auto read =
        parts.read(context, {arguments.has("svg") ? arguments.text("svg").toUtf8() : QByteArray(),
                             arguments.has("file") ? arguments.text("file") : QString()});
    if (!read) {
        Error error = read.error();
        if (error.argument.isEmpty())
            error.argument = QString::fromLatin1(source);
        return error;
    }
    Pasted pasted = std::move(read).value();
    std::erase_if(pasted.layers,
                  [](const PastedLayer& layer) { return layer.layer.objects.empty(); });
    if (pasted.layers.empty())
        return refusal("empty", QStringLiteral("There is nothing in the SVG that can be pasted."),
                       {}, source);
    Totals made;
    for (const PastedLayer& layer : pasted.layers)
        for (const ObjectPtr& object : layer.layer.objects) {
            const Totals more = totals(*object);
            made.objects += more.objects;
            made.segments += more.segments;
        }
    if (const auto room = roomFor(context.project(), made, source); !room)
        return room.error();

    // Every layer is looked at before anything is pasted on one.
    const auto known = layersByName(before);
    std::vector<Target> targets;
    std::int64_t added = 0;
    for (PastedLayer& layer : pasted.layers) {
        Target target{activeIndex, &layer};
        if (toItsLayers && layer.isNamed) {
            layer.layer.name = storableName(layer.layer.name);
            if (const auto same = known.constFind(layer.layer.name); same != known.cend())
                target.place = *same;
            else
                target.place.reset();
        }
        if (!target.place)
            ++added;
        else if (before.layers[*target.place]->locked)
            return lockedLayer(*before.layers[*target.place], source);
        targets.push_back(target);
    }
    if (const auto room = roomForLayers(context.project(), added, source); !room)
        return room.error();
    if (const auto checked = Checker(context, parts, pasted, made.objects).run(); !checked)
        return checked.error();

    geom::Transform move;
    if (arguments.has("centre")) {
        const geom::Bounds bounds = boundsOf(pasted);
        move = geom::Transform::translation(arguments.pair("centre") -
                                            0.5 * (bounds.min + bounds.max));
    }
    std::vector<Id> ids;
    auto after = std::make_shared<Sheet>(before);
    QJsonArray layers;
    for (const Target& target : targets) {
        const Layer& from = target.from->layer;
        std::vector<ObjectPtr> objects;
        objects.reserve(from.objects.size());
        for (const ObjectPtr& object : from.objects) {
            if (qint64(ids.size()) % kObjectsAtATime == 0 &&
                !context.goesOn(std::nullopt, QStringLiteral("Placing the objects")))
                return CommandContext::cancelled();
            auto placed = copyWithNewIds(context, *object);
            if (placed && arguments.has("centre")) {
                placed = transformedObject(*placed.value(), move);
                if (!placed) {
                    Error error = placed.error();
                    error.argument = QStringLiteral("centre");
                    return error;
                }
            }
            if (!placed)
                return placed.error();
            ids.push_back(placed.value()->id);
            objects.push_back(std::move(placed).value());
        }
        std::size_t place = target.place.value_or(after->layers.size());
        if (target.place) {
            after->layers[place] = edited(*after->layers[place], [&](Layer& layer) {
                std::ranges::move(std::move(objects), std::back_inserter(layer.objects));
            });
        } else {
            const auto created = newLayer(context, from.name, from.colour);
            if (!created)
                return created.error();
            after->layers.push_back(edited(from, [&](Layer& layer) {
                layer.id = created.value()->id;
                layer.objects = std::move(objects);
            }));
        }
        const Layer& layer = *after->layers[place];
        if (layers.size() < kMostPerPage)
            layers.append(QJsonObject{{QStringLiteral("id"), layer.id},
                                      {QStringLiteral("name"), layer.name},
                                      {QStringLiteral("new"), !target.place.has_value()},
                                      {QStringLiteral("visible"), layer.visible},
                                      {QStringLiteral("objects"), qint64(from.objects.size())}});
    }
    context.project().sheets[sheetIndex] = std::move(after);

    if (pasted.wasLive > 0)
        pasted.notes.push_back(
            {QStringLiteral("not_live"),
             {},
             pasted.wasLive,
             pasted.wasLive == 1
                 ? QStringLiteral("1 shape or text was changed by another program. It is an "
                                  "ordinary path now, as it looks there.")
                 : QStringLiteral("%1 shapes or texts were changed by another program. They are "
                                  "ordinary paths now, as they look there.")
                       .arg(pasted.wasLive)});
    const auto listed = [&](std::size_t most) {
        QJsonArray some;
        for (std::size_t i = 0; i < std::min(ids.size(), most); ++i)
            some.append(ids[i]);
        return some;
    };
    context.completeList("ids", [&] { return listed(ids.size()); });
    return QJsonObject{{QStringLiteral("total"), qint64(ids.size())},
                       {QStringLiteral("ids"), listed(std::size_t(kMostPerPage))},
                       {QStringLiteral("layers"), layers},
                       {QStringLiteral("layers_total"), qint64(targets.size())},
                       {QStringLiteral("notes"), noteList(pasted.notes)},
                       {QStringLiteral("notes_total"), qint64(pasted.notes.size())}};
}

std::vector<Field> copyArguments() {
    return {objectsField(),
            Field::of(ValueType::OutputFile, "file",
                      "A new file for the SVG instead of the result, for one that is too large for "
                      "a message.")};
}

std::vector<Field> copyResults() {
    return {Field::integer("total", "How many top-level objects were copied.").require(),
            Field::text("svg", "The SVG, unless it went to a file.")};
}

} // namespace

std::vector<Command> clipboardCommands(const ClipParts& parts) {
    std::vector<Command> all;
    const QString about = QStringLiteral(
        "The SVG is that of a project file, with live shapes, texts and groups, in mm and with "
        "the coordinates of the sheet. It has the layers of the objects with their settings, and "
        "other programs show it too. All objects have to be on one sheet. Refused with not_found "
        "if the selector names none, with wrong_sheet if they are on several, and with limit if "
        "the SVG is too large for a message: then give a file.");
    all.push_back(declare("svg.copy", "Give objects as SVG, for the clipboard.",
                          Command::Effect::Reads, copyArguments(), copyResults(),
                          [parts](CommandContext& context, const Arguments& arguments) {
                              return copy(context, arguments, parts);
                          }));
    all.back().details = about;
    all.push_back(declare("svg.cut", "Give objects as SVG, for the clipboard, and delete them.",
                          Command::Effect::Modifies, copyArguments(), copyResults(),
                          [parts](CommandContext& context, const Arguments& arguments) {
                              return cut(context, arguments, parts);
                          }));
    all.back().details = about + QStringLiteral(" Refused with locked if one of them is on a "
                                                "locked layer. After a refusal nothing is "
                                                "deleted.");
    all.push_back(declare(
        "svg.paste", "Put SVG from the clipboard on a sheet.", Command::Effect::Modifies,
        {Field::of(ValueType::Id, "on", "The layer that it goes on top of.").require(),
         Field::text("svg", "The SVG, of svg.copy or of any program."),
         Field::of(ValueType::InputFile, "file",
                   "A file with the SVG instead, for one that is too large for a message."),
         Field::boolean("to_its_layers",
                        "Put each object on the layer with the name it came from, on the sheet of "
                        "the layer \"on\". That one gets only what the SVG has on no layer. A "
                        "layer that the sheet lacks is made with its colour and settings, above "
                        "the others.")
             .orElse(false),
         Field::of(ValueType::Point, "centre",
                   "Where the middle of everything goes. Without it nothing moves.")
             .mm()},
        {Field::integer("total", "How many top-level objects were pasted.").require(),
         Field::of(ValueType::Id, "ids", "The first 1024 of them.").many().require(),
         Field::of(ValueType::Object, "layers",
                   "The first 1024 layers that got something, for each one of the SVG: id, name, "
                   "new, visible, and objects, the number of them.")
             .many()
             .require(),
         Field::integer("layers_total", "How many of these there are.").require(),
         Field::of(ValueType::Object, "notes",
                   "The first 1024 kinds of things that are not as they were in the SVG: code, "
                   "what, count and message.")
             .many()
             .require(),
         Field::integer("notes_total", "How many kinds there are.").require()},
        [parts](CommandContext& context, const Arguments& arguments) {
            return paste(context, arguments, parts);
        }));
    all.back().details = QStringLiteral(
        "SVG of svg.copy keeps everything. A live shape or text that another program changed "
        "becomes an ordinary path as it looks there, with the note not_live. Any other SVG is "
        "read as by project.import, but a pixel is 1/96 inch if the size is in pixels. Refused "
        "with locked if one of the layers is, with empty if there is nothing to paste, with "
        "not_svg or damaged, and with limit or out_of_range if it is too much. After a refusal "
        "nothing is pasted.");
    return all;
}

} // namespace hobel::doc::detail
