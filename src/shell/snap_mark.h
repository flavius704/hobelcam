// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "shell/sheet_index.h"

#include <QPointF>

class QPainter;

namespace hobel::shell {

// Says in the picture what is snapped to: a square for an end, a cross for a crossing, a triangle
// for a middle, a circle for a centre, and two triangles, tip to tip, for a place on an outline.
void paintSnapMark(QPainter& painter, QPointF at, Snap::Kind kind);

} // namespace hobel::shell
