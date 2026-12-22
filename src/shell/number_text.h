// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QString>

#include <optional>

namespace hobel::shell {

// A number as a person types it, with a comma or a point whatever the system uses. A comma is
// never taken for a separator of thousands, since 1,250 can mean both.
std::optional<double> readNumber(const QString& typed);
// As few digits as say it, with the decimal sign of the system.
QString numberText(double value);

} // namespace hobel::shell
