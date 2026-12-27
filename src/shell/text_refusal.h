// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QJsonObject>
#include <QString>

namespace hobel::shell {

// A refusal to say in the window. The message of a command speaks of its arguments, and writes its
// numbers the same way everywhere. This is that message, unless there is a sentence with the names
// that the strip has, and with the numbers as the system writes them.
QString refusalText(const QString& code, const QString& message, const QJsonObject& data);

} // namespace hobel::shell
