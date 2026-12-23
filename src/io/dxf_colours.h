// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"

namespace hobel::io {

// The colours that DXF gives numbers, from 1 on. From 10 to 249 the tens are 24 hues around the
// colour circle; the last digit is a brightness, and odd ones are half as strong.
inline constexpr int kDxfColours = 255;

doc::Colour dxfIndexedColour(int index);

// The lowest number if several are equally near.
int nearestDxfColour(doc::Colour colour);

} // namespace hobel::io
