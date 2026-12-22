// SPDX-License-Identifier: EUPL-1.2
#pragma once

// References from a batch step to ids that an earlier step reported
// (docs/protocol.md, "References between batch steps").

#include "doc/command.h"
#include "doc/result.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <functional>
#include <optional>
#include <vector>

namespace hobel::doc {

// $0.id, $0.ids or $0.ids.2. Says nothing about whether that step or field exists.
struct Reference {
    qint64 step = 0;
    QString field;
    std::optional<qint64> index;
};

// Whether a value of type Id is meant as a reference, well written or not.
bool isReference(const QString& text);

// The references in the arguments of a step. `earlier` holds the commands of the steps
// before it. Refuses with invalid_reference what is wrong whatever the steps do, and
// with invalid_format a selector with a term that cannot be read.
Result<std::vector<Reference>> referencesIn(const Command& command, const QJsonObject& args,
                                            const std::vector<const Command*>& earlier);

// The arguments with ids in place of the references. They passed referencesIn(), and
// `results` holds what each earlier step reported, with complete lists. Refuses with
// empty_reference if there is no such id, and with not_found if sheet= or layer= of a
// selector gets an id of another kind.
Result<QJsonObject> replaceReferences(const Command& command, const QJsonObject& args,
                                      const std::vector<QJsonObject>& results);

} // namespace hobel::doc
