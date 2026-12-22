// SPDX-License-Identifier: EUPL-1.2
#include "doc/references.h"

#include "doc/selector.h"

#include <QSet>
#include <QStringList>

#include <algorithm>
#include <limits>

namespace hobel::doc {

namespace {

// Decimal, without sign or leading zeros. One too large for qint64 is written well all
// the same, and lies past every step and every list.
std::optional<qint64> wholeNumber(const QString& text) {
    const bool digits =
        std::all_of(text.begin(), text.end(), [](QChar c) { return c >= u'0' && c <= u'9'; });
    if (text.isEmpty() || !digits || (text.size() > 1 && text[0] == u'0'))
        return std::nullopt;
    bool fits = false;
    const qint64 number = text.toLongLong(&fits);
    return fits ? number : std::numeric_limits<qint64>::max();
}

std::optional<Reference> parseReference(const QString& text) {
    if (!isReference(text))
        return std::nullopt;
    const QStringList parts = text.sliced(1).split(u'.');
    if (parts.size() < 2 || parts.size() > 3 || parts[1].isEmpty())
        return std::nullopt;
    const auto step = wholeNumber(parts[0]);
    if (!step)
        return std::nullopt;
    Reference reference{*step, parts[1], std::nullopt};
    if (parts.size() == 3) {
        reference.index = wholeNumber(parts[2]);
        if (!reference.index)
            return std::nullopt;
    }
    return reference;
}

Error refused(const char* code, const QString& argument, QString message, QString hint) {
    return {QString::fromLatin1(code), std::move(message), std::move(hint), argument};
}

// Where a reference stands.
struct Place {
    QString argument;
    bool takesList = false;     // or needs exactly one id
    std::optional<IdKind> kind; // for sheet= and layer= in a selector
};

// The ids to write for a reference.
using Lookup = std::function<Result<QStringList>(const QString& reference, const Place& place)>;

Result<QString> replaceInSelector(const QString& text, const QString& argument,
                                  const Lookup& lookup) {
    const auto found = selectorReferences(text, argument);
    if (!found)
        return found.error();
    QString replaced;
    QSet<QString> looked;
    QSet<QString> written;
    qsizetype done = 0;
    for (const SelectorReference& reference : found.value()) {
        const QString name = text.mid(reference.at, reference.size);
        replaced += text.mid(done, reference.at - done);
        done = reference.at + reference.size;
        // Each list and each id once, or a short text could stand for one of any length.
        if (!reference.kind && looked.contains(name))
            continue;
        const auto ids = lookup(name, {argument, !reference.kind, reference.kind});
        if (!ids)
            return ids.error();
        if (reference.kind) {
            replaced += ids.value().join(u' ');
            continue;
        }
        looked.insert(name);
        QStringList added;
        for (const QString& id : ids.value())
            if (!written.contains(id)) {
                written.insert(id);
                added << id;
            }
        replaced += added.join(u' ');
    }
    return replaced + text.mid(done);
}

// Goes through every place that may hold a reference, in the order the command
// declares its arguments. A value of the wrong type is left to checkArguments().
Result<QJsonObject> replaceAll(const Command& command, const QJsonObject& args,
                               const Lookup& lookup) {
    QJsonObject replaced = args;
    for (const Field& field : command.arguments) {
        const QJsonValue value = args.value(field.name);
        if ((field.type != ValueType::Id && field.type != ValueType::Selector) ||
            value.isUndefined())
            continue;
        const QJsonArray items = field.list ? value.toArray() : QJsonArray{value};
        QJsonArray result;
        bool changed = false;
        for (const QJsonValue& item : items) {
            const QString text = item.toString();
            if (field.type == ValueType::Selector && text.contains(u'$')) {
                const auto selector = replaceInSelector(text, field.name, lookup);
                if (!selector)
                    return selector.error();
                result.append(selector.value());
                changed = true;
            } else if (field.type == ValueType::Id && isReference(text)) {
                const auto ids = lookup(text, {field.name, field.list, std::nullopt});
                if (!ids)
                    return ids.error();
                for (const QString& id : ids.value())
                    result.append(id);
                changed = true;
            } else {
                result.append(item);
            }
        }
        if (changed)
            replaced[field.name] = field.list ? QJsonValue(result) : result[0];
    }
    return replaced;
}

QString idFields(const Command& command) {
    QStringList names;
    for (const Field& field : command.results)
        if (field.type == ValueType::Id)
            names << field.name;
    return names.join(QStringLiteral(", "));
}

Result<Reference> checkReference(const QString& text, const Place& place,
                                 const std::vector<const Command*>& earlier) {
    const auto wrong = [&](const QString& problem, const QString& hint) {
        return refused("invalid_reference", place.argument,
                       QStringLiteral("The reference \"%1\" %2.").arg(text, problem), hint);
    };
    const auto reference = parseReference(text);
    if (!reference)
        return wrong(QStringLiteral("is not written correctly"),
                     place.kind ? QStringLiteral("Write $0.id for the id in field id of step 0. A "
                                                 "name that starts with $ goes in quotes.")
                                : QStringLiteral("Write $0.id for the id in field id of step 0, "
                                                 "$0.ids for all ids of a list and $0.ids.2 for "
                                                 "the third."));
    if (reference->step >= qint64(earlier.size()))
        return wrong(
            QStringLiteral("does not name an earlier step"),
            QStringLiteral("Steps count from 0, and this is step %1.").arg(earlier.size()));
    const Command& source = *earlier[std::size_t(reference->step)];
    const auto field =
        std::find_if(source.results.begin(), source.results.end(), [&](const Field& f) {
            return f.name == reference->field && f.type == ValueType::Id;
        });
    if (field == source.results.end()) {
        const QString names = idFields(source);
        return wrong(QStringLiteral("names no id that %1 reports").arg(source.name),
                     names.isEmpty() ? QStringLiteral("%1 reports no ids.").arg(source.name)
                                     : QStringLiteral("Its fields with ids: %1.").arg(names));
    }
    if (reference->index && !field->list)
        return wrong(QStringLiteral("has an index, but the field holds one id"),
                     QStringLiteral("Leave out the last number."));
    if (field->list && !reference->index && !place.takesList)
        return wrong(QStringLiteral("is a list, and one id is needed here"),
                     QStringLiteral("Say which one, such as %1.0 for the first.").arg(text));
    return *reference;
}

Result<QStringList> idsFor(const QString& text, const Place& place,
                           const std::vector<QJsonObject>& results) {
    const auto empty = [&](const QString& problem) {
        return refused(
            "empty_reference", place.argument,
            QStringLiteral("The reference \"%1\" stands for no id: %2.").arg(text, problem), {});
    };
    const auto reference = parseReference(text);
    Q_ASSERT(reference && std::size_t(reference->step) < results.size());
    const QJsonValue value = results[std::size_t(reference->step)].value(reference->field);
    if (value.isUndefined())
        return empty(QStringLiteral("the step did not report one"));
    QStringList ids;
    if (!value.isArray()) {
        ids << value.toString();
    } else {
        const QJsonArray list = value.toArray();
        if (list.isEmpty())
            return empty(QStringLiteral("the list is empty"));
        if (reference->index) {
            if (*reference->index >= list.size())
                return empty(QStringLiteral("the list has %1 ids, counted from 0")
                                 .arg(QString::number(list.size())));
            ids << list[qsizetype(*reference->index)].toString();
        } else {
            for (const QJsonValue& id : list)
                ids << id.toString();
        }
    }
    // Written into the selector, an id of another kind would read as a name, and could
    // name the wrong sheet or layer.
    if (place.kind && (!isId(ids[0]) || kindOf(ids[0]) != *place.kind))
        return refused("not_found", place.argument,
                       QStringLiteral("There is no %1 %2.")
                           .arg(*place.kind == IdKind::Sheet ? QStringLiteral("sheet")
                                                             : QStringLiteral("layer"),
                                ids[0]),
                       QStringLiteral("\"%1\" stands for %2.").arg(text, ids[0]));
    return ids;
}

} // namespace

bool isReference(const QString& text) {
    return text.startsWith(u'$');
}

Result<std::vector<Reference>> referencesIn(const Command& command, const QJsonObject& args,
                                            const std::vector<const Command*>& earlier) {
    std::vector<Reference> found;
    const auto checked = replaceAll(
        command, args, [&](const QString& text, const Place& place) -> Result<QStringList> {
            const auto reference = checkReference(text, place, earlier);
            if (!reference)
                return reference.error();
            found.push_back(reference.value());
            return QStringList{text};
        });
    if (!checked)
        return checked.error();
    return found;
}

Result<QJsonObject> replaceReferences(const Command& command, const QJsonObject& args,
                                      const std::vector<QJsonObject>& results) {
    return replaceAll(command, args, [&](const QString& text, const Place& place) {
        return idsFor(text, place, results);
    });
}

} // namespace hobel::doc
