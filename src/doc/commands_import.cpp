// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"

#include <QFileInfo>
#include <QHash>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace hobel::doc::detail {

namespace {

using geom::Vec2;

struct NamedUnit {
    const char* name;
    double millimetres;
};
constexpr std::array kUnits{NamedUnit{"mm", 1.0},         NamedUnit{"cm", 10.0},
                            NamedUnit{"m", 1000.0},       NamedUnit{"inch", 25.4},
                            NamedUnit{"foot", 304.8},     NamedUnit{"point", 25.4 / 72},
                            NamedUnit{"pixel", 25.4 / 96}};

const char* const kMerge = "merge";
const char* const kNew = "new";

const char* const kByFile = "file";
const char* const kByColour = "colour";

// How many objects are placed between two questions whether to go on.
constexpr std::int64_t kObjectsAtATime = 4096;

// Files can hold what a name may not (nameArgument()).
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

// Where the layers of a sheet are by their names, the upper one of several with the same.
QHash<QString, std::size_t> layersByName(const Sheet& sheet) {
    QHash<QString, std::size_t> all;
    for (std::size_t i = 0; i < sheet.layers.size(); ++i)
        all.insert(sheet.layers[i]->name, i);
    return all;
}

std::int64_t layerCount(const Project& project) {
    std::int64_t count = 0;
    for (const auto& sheet : project.sheets)
        count += std::int64_t(sheet->layers.size());
    return count;
}

// Puts the objects of a drawing on a sheet.
class Placer {
public:
    Placer(CommandContext& context, Vec2 by, std::int64_t total)
        : m_context(context), m_by(by), m_total(total) {}

    // The new objects, which are `from` without a change but the move.
    Result<std::vector<ObjectPtr>> objects(std::vector<ImportedObject> from) {
        std::vector<ObjectPtr> placed;
        placed.reserve(from.size());
        for (ImportedObject& object : from) {
            const auto done = std::int64_t(m_ids.size());
            if (done % kObjectsAtATime == 0 &&
                !m_context.goesOn(double(done) / double(m_total),
                                  QStringLiteral("Placing the objects")))
                return CommandContext::cancelled();
            const auto id = m_context.newId(IdKind::Object);
            if (!id)
                return id.error();
            Path path;
            path.contours = std::move(object.contours);
            Object made{id.value(), std::move(path), {}};
            if (m_by == Vec2{}) {
                placed.push_back(std::make_shared<const Object>(std::move(made)));
            } else {
                auto moved = transformedObject(made, geom::Transform::translation(m_by));
                if (!moved) {
                    Error error = moved.error();
                    error.argument = QStringLiteral("at");
                    return error;
                }
                placed.push_back(std::move(moved).value());
            }
            m_ids.push_back(id.value());
        }
        return placed;
    }

    const std::vector<Id>& ids() const { return m_ids; }

private:
    CommandContext& m_context;
    Vec2 m_by;
    std::int64_t m_total;
    std::vector<Id> m_ids;
};

Result<QJsonObject> importFile(CommandContext& context, const Arguments& arguments,
                               const DrawingReader& reader) {
    // Everything that is wrong without the file comes before the time it takes to read it.
    const auto named = sheetArgument(context.project(), arguments, "sheet");
    if (!named)
        return named.error();
    const Sheet& before = *named.value();
    const std::size_t sheetIndex =
        std::size_t(std::ranges::find(context.project().sheets, before.id,
                                      [](const auto& s) { return s->id; }) -
                    context.project().sheets.begin());

    ImportRequest request;
    request.file = arguments.text("file");
    if (arguments.has("units")) {
        const QString units = arguments.text("units");
        request.millimetresPerUnit = std::ranges::find_if(kUnits, [&](const NamedUnit& unit) {
                                         return units == QLatin1String(unit.name);
                                     })->millimetres;
    }
    if (arguments.has("page"))
        request.page = arguments.integer("page");
    request.layersByColour = arguments.text("layers_by") == QLatin1String(kByColour);
    auto read = reader(context, request);
    if (!read)
        return read.error();
    ImportedDrawing drawing = std::move(read).value();

    Totals made;
    for (const ImportedLayer& layer : drawing.layers)
        for (const ImportedObject& object : layer.objects) {
            ++made.objects;
            for (const geom::Contour& contour : object.contours)
                made.segments += std::int64_t(contour.segments().size());
        }
    if (const auto room = roomFor(context.project(), made, "file"); !room) {
        Error error = room.error();
        error.hint = QStringLiteral("Import it into a project of its own.");
        return error;
    }

    Vec2 by;
    if (arguments.has("at") && !drawing.bounds.empty())
        by = arguments.pair("at") - drawing.bounds.min;

    // A layer without a name is called like the file.
    const QFileInfo file(request.file);
    const QString fileName =
        storableName(file.completeBaseName().isEmpty() ? file.fileName() : file.completeBaseName());
    const bool merges = arguments.text("same_layers") == QLatin1String(kMerge);
    const auto known = merges ? layersByName(before) : QHash<QString, std::size_t>();
    const auto nameOf = [&](const ImportedLayer& layer) {
        const QString own = storableName(layer.name);
        return own.isEmpty() ? fileName : own;
    };

    // Past this the project could not be saved any more.
    const std::int64_t added = std::ranges::count_if(
        drawing.layers, [&](const ImportedLayer& layer) { return !known.contains(nameOf(layer)); });
    if (const std::int64_t all = layerCount(context.project()) + added;
        added > 0 && all > kMostLayers)
        return refusal("out_of_range",
                       QStringLiteral("This would make %1 layers in the project, more than %2.")
                           .arg(all)
                           .arg(kMostLayers),
                       QStringLiteral("Put what is in the file on fewer layers first."), "file");

    Placer placer(context, by, made.objects);
    auto after = std::make_shared<Sheet>(before);
    QJsonArray layers;
    for (ImportedLayer& layer : drawing.layers) {
        const QString name = nameOf(layer);
        const auto count = qint64(layer.objects.size());
        const std::size_t same = known.value(name, before.layers.size());
        const bool isNew = same == before.layers.size();
        if (!isNew && count > 0 && before.layers[same]->locked)
            return refusal("locked",
                           QStringLiteral("Layer %1, \"%2\", is locked, and the file has objects "
                                          "for it.")
                               .arg(before.layers[same]->id, name),
                           QStringLiteral("Unlock it, or pass same_layers new."), "file");
        auto objects = placer.objects(std::move(layer.objects));
        if (!objects)
            return objects.error();
        Id id;
        if (isNew) {
            auto created = newLayer(context, name, layer.colour);
            if (!created)
                return created.error();
            id = created.value()->id;
            after->layers.push_back(edited(*created.value(), [&](Layer& l) {
                l.visible = layer.visible;
                l.locked = layer.locked;
                l.objects = std::move(objects).value();
            }));
        } else {
            id = before.layers[same]->id;
            if (count > 0)
                after->layers[same] = edited(*after->layers[same], [&](Layer& l) {
                    std::ranges::move(std::move(objects).value(), std::back_inserter(l.objects));
                });
        }
        if (layers.size() < kMostPerPage)
            layers.append(QJsonObject{{QStringLiteral("id"), id},
                                      {QStringLiteral("name"), name},
                                      {QStringLiteral("new"), isNew},
                                      {QStringLiteral("objects"), count}});
    }
    context.project().sheets[sheetIndex] = std::move(after);

    const std::vector<Id>& ids = placer.ids();
    const auto listed = [&](std::size_t most) {
        QJsonArray some;
        for (std::size_t i = 0; i < std::min(ids.size(), most); ++i)
            some.append(ids[i]);
        return some;
    };
    context.completeList("ids", [&] { return listed(ids.size()); });
    QJsonObject result{{QStringLiteral("total"), qint64(ids.size())},
                       {QStringLiteral("ids"), listed(std::size_t(kMostPerPage))},
                       {QStringLiteral("layers"), layers},
                       {QStringLiteral("layers_total"), qint64(drawing.layers.size())},
                       {QStringLiteral("notes"), noteList(drawing.notes)},
                       {QStringLiteral("notes_total"), qint64(drawing.notes.size())}};
    if (!drawing.bounds.empty()) {
        const Vec2 min = drawing.bounds.min + by;
        const Vec2 max = drawing.bounds.max + by;
        result.insert(QStringLiteral("min"), QJsonArray{min.x, min.y});
        result.insert(QStringLiteral("max"), QJsonArray{max.x, max.y});
    }
    if (drawing.pageCount)
        result.insert(QStringLiteral("pages"), *drawing.pageCount);
    result.insert(QStringLiteral("takes_layers_by"), drawing.canSortByColour);
    return result;
}

} // namespace

Command importCommand(DrawingReader reader) {
    QStringList units;
    for (const NamedUnit& unit : kUnits)
        units << QString::fromLatin1(unit.name);
    Command command = declare(
        "project.import",
        "Put the content of a drawing file on a sheet: SVG, DXF, DWG, PDF, AI, EPS, CDR or "
        "WMF.",
        Command::Effect::Modifies,
        {Field::of(ValueType::Id, "sheet", "The sheet it goes on.").require(),
         Field::of(ValueType::InputFile, "file",
                   "The SVG, DXF, DWG, PDF, AI, EPS, PostScript, CDR or WMF file.")
             .require(),
         Field::choice("units",
                       "What one unit of the file is. Counts before what the file says, and is "
                       "needed if the file does not say it.",
                       units),
         Field::integer("page",
                        "Which page of a PDF, PostScript or CDR file. Without it the first.")
             .from(1),
         Field::choice(
             "layers_by",
             "What makes the layers of a PDF or AI file: those of the file, or one for each "
             "colour of lines and fillings. Pages without layers are always sorted by "
             "colour.",
             {QString::fromLatin1(kByFile), QString::fromLatin1(kByColour)})
             .orElse(QString::fromLatin1(kByFile)),
         Field::choice("same_layers",
                       "What to do with a layer whose name the sheet has already: merge its "
                       "objects into that one, or make a new one.",
                       {QString::fromLatin1(kMerge), QString::fromLatin1(kNew)})
             .orElse(QString::fromLatin1(kMerge)),
         Field::of(ValueType::Point, "at",
                   "Where the lower left corner of the content goes. Without it the content "
                   "keeps the coordinates of the file.")
             .mm()},
        {Field::integer("total", "How many objects there are.").require(),
         Field::of(ValueType::Id, "ids", "The first 1024 of the new objects.").many().require(),
         Field::of(ValueType::Object, "layers",
                   "The first 1024 layers of the file, bottom to top: id, name, new, and "
                   "objects, the number of them.")
             .many()
             .require(),
         Field::integer("layers_total", "How many layers there are.").require(),
         Field::of(ValueType::Object, "notes",
                   "The first 1024 kinds of things that are not here as they were in the file: "
                   "code, what, count and message.")
             .many()
             .require(),
         Field::integer("notes_total", "How many kinds there are.").require(),
         Field::of(ValueType::Point, "min", "Lower left corner, if there are any objects.").mm(),
         Field::of(ValueType::Point, "max", "Upper right corner, if there are any objects.").mm(),
         Field::integer("pages", "How many pages a PDF, PostScript or CDR file has."),
         Field::of(ValueType::Boolean, "takes_layers_by",
                   "Whether layers_by makes a difference for this kind of file.")
             .require()},
        [reader = std::move(reader)](CommandContext& context, const Arguments& arguments) {
            return importFile(context, arguments, reader);
        });
    command.details = QStringLiteral(
        "The format is recognised by the content of the file. New layers come on top, in the "
        "order of the file, and have its colours and what is hidden and locked there. A layer "
        "that others are merged into stays as it is, so hidden objects can become visible. "
        "Objects on no layer come to one named after the file. Nothing is joined, closed or "
        "cleaned up: a filled shape that the file leaves open stays open. Only in EPS and "
        "PostScript files a contour is closed if it ends exactly where it begins, as many "
        "programs write closed ones like that, and also a filled one whose own path cannot be "
        "had, as on a page that is scaled by its device. Refused with "
        "unknown_units if neither the file nor units says how large it "
        "is; the data of the error then has min and max in units of the file. A point is 1/72 "
        "inch and a pixel 1/96. The lower left corner of a PDF page comes to 0,0. If the drawing "
        "on it is not at full size, use transform.scale afterwards. AI files of "
        "Illustrator 9 and later can be read if they were saved with PDF content, and are refused "
        "with no_pdf_content otherwise. Older ones are read too, and keep the coordinates of the "
        "file. EPS and "
        "PostScript files need Ghostscript: without it they are refused with missing_converter. "
        "They "
        "keep the coordinates of the file, and count as PDF files for page and layers_by. DWG "
        "files need LibreDWG in the same way. A note with the code not_converted says what it left "
        "out, and one with converter_errors that it could not read all of the file. CDR "
        "files of CorelDRAW need cdr2xhtml from libcdr, or Inkscape, which reads only the first "
        "page. These often lose the filling of a shape, so shapes with neither a line nor a "
        "filling are taken too, with a note with the code unpainted. "
        "WMF files have one layer for each colour. Many of them do not say how large they are and "
        "need units.");
    return command;
}

} // namespace hobel::doc::detail
