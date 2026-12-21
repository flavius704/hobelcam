// SPDX-License-Identifier: EUPL-1.2
#pragma once

// Every tolerance in HobelCAM, in millimetres unless the name says otherwise.
// Do not write such numbers anywhere else.
namespace hobel::geom::tol {

// Points closer than this are the same point. Far above the rounding error of
// coordinates on a sheet (about 5e-13 mm at 2.5 m), far below anything a
// machine can do.
inline constexpr double kSamePoint = 1e-6;

// Largest distance between a curve and what replaces it, for example an
// ellipse stored as cubics.
inline constexpr double kCurve = 1e-3;

// Default gap that "join" closes. The user can change it for each call.
inline constexpr double kJoinGap = 1e-2;

} // namespace hobel::geom::tol
