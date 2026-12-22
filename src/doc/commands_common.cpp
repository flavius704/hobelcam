// SPDX-License-Identifier: EUPL-1.2
#include "doc/commands_common.h"
#include "doc/selector.h"

#include <QSet>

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
                                               const Arguments& arguments) {
    const QString argument = QStringLiteral("objects");
    const auto selector = parseSelector(arguments.text("objects"), argument);
    if (!selector)
        return selector.error();
    return resolve(context.project(), selector.value(), context.selection(), argument);
}

Result<ObjectPtr> copyWithNewIds(CommandContext& context, const Object& object) {
    const auto id = context.newId(IdKind::Object);
    if (!id)
        return id.error();
    Object copy = object;
    copy.id = id.value();
    if (const auto* group = std::get_if<Group>(&object.content)) {
        Group children;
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

} // namespace hobel::doc::detail
