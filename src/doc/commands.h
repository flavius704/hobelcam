// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/command.h"

namespace hobel::doc {

// project.info, history, undo, redo and batch; sheet.* and layer.* (HANDOFF section
// 8). Refused if one of them does not pass declarationProblems() or its name is
// taken.
Result<bool> addStructureCommands(Registry& registry);

} // namespace hobel::doc
