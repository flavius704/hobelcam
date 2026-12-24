// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "geom/contour.h"

#include <QByteArray>

#include <optional>

// What the writers for other programs have in common.
namespace hobel::io {

// Exported lengths are rounded to this many decimals of a millimetre. That is far below what
// counts as a difference, and hides what turning the y axis over does to the last digits.
inline constexpr int kDecimals = 9;

// To the nearest number with kDecimals decimals.
double roundedLength(double value);
geom::Vec2 roundedPoint(geom::Vec2 p);

// Without an exponent, as simple programs do not read one, and without zeros at the end. The
// value must be finite.
QByteArray decimalText(double value, int decimals = kDecimals);

struct Circle {
    geom::Vec2 centre;
    double radius = 0.0;
};
// Set if the contour is one whole circle. CAM programs look for those to drill.
std::optional<Circle> wholeCircle(const geom::Contour& contour);

} // namespace hobel::io
