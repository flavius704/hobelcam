// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/draw_tool.h"

#include <QIcon>

namespace hobel::shell {

// For the button of a tool. Null for the one that selects.
QIcon toolIcon(const DrawTool* tool, const QColor& colour);

} // namespace hobel::shell
