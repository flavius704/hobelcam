// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/tool.h"

#include <QIcon>

namespace hobel::shell {

// For the button of a tool.
QIcon toolIcon(const Tool& tool, const QColor& colour);

} // namespace hobel::shell
