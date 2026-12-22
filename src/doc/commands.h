// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/command.h"

namespace hobel::doc {

// Each adds a group of commands (HANDOFF section 8). Refused if one of them does not
// pass declarationProblems() or its name is taken.

// project.info, history, undo, redo and batch; sheet.* and layer.*.
Result<bool> addStructureCommands(Registry& registry);
// draw.* except draw.text.
Result<bool> addDrawCommands(Registry& registry);
// query.*, the reads that take a selector.
Result<bool> addQueryCommands(Registry& registry);
// transform.*: move, rotate, scale, mirror, skew, array, align, distribute.
Result<bool> addTransformCommands(Registry& registry);
// arrange.*: copy, delete, group, ungroup, convert-to-path.
Result<bool> addArrangeCommands(Registry& registry);

} // namespace hobel::doc
