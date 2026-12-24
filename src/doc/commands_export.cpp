// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"

#include <algorithm>
#include <set>
#include <utility>

namespace hobel::doc::detail {

namespace {

const char* const kFormats[]{"svg", "dxf"};

// The sheet with only the chosen objects, and only the layers that have any of them.
Result<Sheet> chosenPart(const CommandContext& context, const Arguments& arguments,
                         const Sheet& whole) {
    const auto places = chosenObjects(context, arguments);
    if (!places)
        return places.error();
    if (places.value().empty())
        return refusal("not_found", QStringLiteral("The selector names no objects."), {},
                       "objects");
    std::set<Id> chosen;
    for (const ObjectPlace& place : places.value()) {
        const Id& on = place.sheet->id;
        if (on != whole.id)
            return refusal("wrong_sheet",
                           QStringLiteral("Object %1 is on sheet %2, not on %3.")
                               .arg(place.object->id, on, whole.id),
                           QStringLiteral("Add sheet=%1 to the filters, or export the sheets one "
                                          "by one.")
                               .arg(whole.id),
                           "objects");
        chosen.insert(place.object->id);
    }
    Sheet part = whole;
    part.layers.clear();
    for (const LayerPtr& layer : whole.layers) {
        LayerPtr rest = edited(*layer, [&](Layer& l) {
            std::erase_if(l.objects,
                          [&](const ObjectPtr& object) { return !chosen.contains(object->id); });
        });
        if (!rest->objects.empty())
            part.layers.push_back(std::move(rest));
    }
    return part;
}

Result<QJsonObject> exportFile(CommandContext& context, const Arguments& arguments,
                               const DrawingWriter& writer) {
    const auto named = sheetArgument(context.project(), arguments, "sheet");
    if (!named)
        return named.error();

    ExportRequest request;
    request.file = arguments.text("file");
    request.mayOverwrite = arguments.boolean("overwrite");
    if (arguments.has("format")) {
        request.format = arguments.text("format");
    } else {
        const auto* const ending = std::ranges::find_if(kFormats, [&](const char* format) {
            return request.file.endsWith(u'.' + QString::fromLatin1(format), Qt::CaseInsensitive);
        });
        if (ending == std::end(kFormats))
            return refusal("unknown_format",
                           QStringLiteral("The name of the file does not say its format."),
                           QStringLiteral("Let it end with .svg or .dxf, or pass format."), "file");
        request.format = QString::fromLatin1(*ending);
    }

    Sheet sheet = *named.value();
    if (arguments.has("objects")) {
        auto part = chosenPart(context, arguments, sheet);
        if (!part)
            return part.error();
        sheet = std::move(part).value();
    }
    qint64 total = 0;
    for (const LayerPtr& layer : sheet.layers)
        total += qint64(layer->objects.size());

    const auto written = writer(context, sheet, request);
    if (!written)
        return written.error();
    return QJsonObject{{QStringLiteral("file"), request.file},
                       {QStringLiteral("format"), request.format},
                       {QStringLiteral("total"), total},
                       {QStringLiteral("notes"), noteList(written.value())},
                       {QStringLiteral("notes_total"), qint64(written.value().size())}};
}

} // namespace

Command exportCommand(DrawingWriter writer) {
    QStringList formats;
    for (const char* format : kFormats)
        formats << QString::fromLatin1(format);
    Command command = declare(
        "project.export", "Write a sheet as an SVG or DXF file for other programs.",
        Command::Effect::Reads,
        {Field::of(ValueType::Id, "sheet", "The sheet.").require(),
         Field::of(ValueType::OutputFile, "file", "The file to write.").require(),
         Field::of(ValueType::Selector, "objects",
                   "Only these objects of the sheet: ids, selected, or filters such as "
                   "\"layer=Cut closed\"."),
         Field::choice("format", "Needed if the name of the file does not end with one of these.",
                       formats),
         Field::boolean("overwrite",
                        "Replace the file if it exists. Only if the person asked for it.")
             .orElse(false)},
        {Field::text("file", "The file that was written.").require(),
         Field::text("format", "Its format.").require(),
         Field::integer("total", "How many objects are in it. Groups count as one.").require(),
         Field::of(ValueType::Object, "notes",
                   "The first 1024 kinds of things that the file holds in another way than the "
                   "project: code, what, count and message.")
             .many()
             .require(),
         Field::integer("notes_total", "How many kinds there are.").require()},
        [writer = std::move(writer)](CommandContext& context, const Arguments& arguments) {
            return exportFile(context, arguments, writer);
        });
    command.details = QStringLiteral(
        "Sizes are in mm. Layers keep their names, order and colours, and what is hidden or "
        "locked, as far as the format can hold it. With objects, layers without any of them are "
        "left out. DXF has no curves here: they become arcs within 0.001 mm. The project does "
        "not change, and exporting is not saving. Refused with already_exists if there is a file "
        "and overwrite is not given.");
    return command;
}

} // namespace hobel::doc::detail
