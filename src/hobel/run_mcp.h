// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/command.h"

#include <QString>
#include <QStringList>

namespace hobel::mcp {

// `hobel mcp --root <directory>`: serves an agent on stdin and stdout until stdin ends. Gives the
// exit code. Needs a QCoreApplication. May end the process itself.
int runServer(const QStringList& arguments, const doc::Registry& commands, const QString& program);

} // namespace hobel::mcp
