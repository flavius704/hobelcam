// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"
#include "doc/selector.h"

#include <QSet>

#include <algorithm>

// What is selected in the window (docs/protocol.md, "GUI selection").
namespace hobel::doc::detail {

namespace {

constexpr auto kReads = Command::Effect::Reads;

Error noWindow() {
    return refusal("no_gui", QStringLiteral("There is no window, so there is no selection."));
}

QJsonArray texts(const std::vector<Id>& ids, const Page& page) {
    QJsonArray array;
    for (std::size_t i = page.begin; i < page.end; ++i)
        array.append(ids[i]);
    return array;
}

QJsonObject selectionPage(const std::vector<Id>& sorted, const Page& page,
                          std::int64_t generation) {
    QJsonObject value = pageJson(page, sorted.size(), "ids", texts(sorted, page));
    value.insert(QStringLiteral("generation"), qint64(generation));
    return value;
}

std::vector<Field> selectionResults() {
    std::vector<Field> results =
        pageResults(Field::of(ValueType::Id, "ids", "The selected objects, sorted as text."));
    results.push_back(
        Field::integer("generation", "Grows whenever other objects are selected.").require());
    return results;
}

Page firstPage(std::size_t total) {
    return {0, std::min(total, std::size_t(kMostPerPage))};
}

Result<QJsonObject> get(CommandContext& context, const Arguments& arguments) {
    if (!context.selection())
        return noWindow();
    const std::int64_t generation = context.selectionGeneration();
    if (arguments.has("generation") && arguments.integer("generation") != generation)
        return refusal(
            "selection_changed",
            QStringLiteral("The selection has changed: it is at generation %1.").arg(generation),
            QStringLiteral("Start again from offset 0."), "generation");
    std::vector<Id> ids = *context.selection();
    std::sort(ids.begin(), ids.end());
    const auto page = pageOf(arguments, ids.size());
    if (!page)
        return page.error();
    return selectionPage(ids, page.value(), generation);
}

Result<QJsonObject> set(CommandContext& context, const Arguments& arguments) {
    if (!context.selection())
        return noWindow();
    const bool byIds = arguments.has("ids");
    if (byIds == arguments.has("select"))
        return refusal(byIds ? "invalid_params" : "missing_argument",
                       QStringLiteral("Give either ids or select, not %1.")
                           .arg(byIds ? QStringLiteral("both") : QStringLiteral("neither")),
                       {}, byIds ? "select" : "ids");
    std::vector<Id> chosen;
    std::vector<Id> ignored;
    if (byIds) {
        QSet<Id> wanted;
        for (const QJsonValue& value : arguments.list("ids")) {
            const Id id = value.toString();
            if (wanted.contains(id))
                return refusal("invalid_params", QStringLiteral("%1 is listed twice.").arg(id), {},
                               "ids");
            wanted.insert(id);
        }
        for (const SheetPtr& sheet : context.project().sheets)
            for (const LayerPtr& layer : sheet->layers)
                for (const ObjectPtr& object : layer->objects)
                    if (wanted.remove(object->id))
                        chosen.push_back(object->id);
        ignored.assign(wanted.begin(), wanted.end());
        std::sort(ignored.begin(), ignored.end());
    } else {
        const QString argument = QStringLiteral("select");
        const auto selector = parseSelector(arguments.text("select"), argument);
        if (!selector)
            return selector.error();
        const auto places =
            resolve(context.project(), selector.value(), context.selection(), argument);
        if (!places)
            return places.error();
        for (const ObjectPlace& place : places.value())
            chosen.push_back(place.object->id);
    }
    std::sort(chosen.begin(), chosen.end());
    const auto generation = context.select(chosen);
    if (!generation)
        return generation.error();
    QJsonObject value = selectionPage(chosen, firstPage(chosen.size()), generation.value());
    if (byIds)
        value.insert(
            QStringLiteral("ignored"),
            QJsonObject{{QStringLiteral("total"), qint64(ignored.size())},
                        {QStringLiteral("ids"), texts(ignored, firstPage(ignored.size()))}});
    return value;
}

} // namespace

std::vector<Command> selectionCommands() {
    std::vector<Command> all;
    Command getCommand = declare(
        "selection.get", "List what is selected in the window.", kReads,
        withPaging({Field::integer("generation", "The generation of the first page, for the "
                                                 "pages after it.")
                        .from(0)}),
        selectionResults(), get);
    getCommand.details = QStringLiteral(
        "Refused with no_gui if no window shows the project, and with selection_changed if the "
        "selection is no longer at the given generation.");
    all.push_back(std::move(getCommand));

    std::vector<Field> results = selectionResults();
    results.push_back(Field::of(ValueType::Object, "ignored",
                                "With ids: the total and the ids that were not selected."));
    Command setCommand =
        declare("selection.set", "Select other objects in the window.", kReads,
                {Field::of(ValueType::Id, "ids", "The objects to select, none to clear.").many(),
                 Field::of(ValueType::Selector, "select", "Which objects to select.")},
                std::move(results), set);
    setCommand.details = QStringLiteral(
        "Takes either ids or select. Ids that are gone or inside a group are ignored and "
        "reported; in select they are refused. Returns the first page, as selection.get does. "
        "Refused with no_gui if no window shows the project. Not an undo step.");
    all.push_back(std::move(setCommand));
    for (Command& command : all)
        command.allowedInBatch = false;
    return all;
}

} // namespace hobel::doc::detail
