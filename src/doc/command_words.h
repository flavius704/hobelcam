// SPDX-License-Identifier: EUPL-1.2
// What the messages, the help and the schemas say in the same words. Only for src/doc.
#pragma once

#include "doc/command.h"

#include <QString>

namespace hobel::doc::detail {

// Whole numbers up to here survive the trip through JSON's double.
inline constexpr double kLargestInteger = 9007199254740991.0;

QString typeName(ValueType type);
QString unitText(Unit unit);

} // namespace hobel::doc::detail
