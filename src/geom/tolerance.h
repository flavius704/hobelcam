// SPDX-License-Identifier: EUPL-1.2
#pragma once

// Every tolerance in HobelCAM, in millimetres unless the name says otherwise.
// Do not write such numbers anywhere else.
namespace hobel::geom::tol {

// Points at most this far apart are the same point. Far above the rounding error of
// coordinates on a sheet (about 5e-13 mm at 2.5 m), far below anything a
// machine can do.
inline constexpr double kSamePoint = 1e-6;

// Sums of lengths that are compared to find the least one are made of steps of this size, see
// evenly() in compare.h. About kSamePoint, and a power of two, so that adding them is exact.
inline constexpr double kEvenStep = 0x1p-20;

// Two ways that begin at one place run on each other as long as they are no farther apart. Closer
// than kSamePoint, as ways that part smoothly are so for a while too.
inline constexpr double kSameWay = 1e-9;

// Two places are taken as neighbours, with nothing left between them to halve, if they are no
// farther apart than this share of their distance from the origin: a few last digits. Up to
// 1e9 mm, the farthest a project goes, that is less than kSamePoint.
inline constexpr double kNextPlaces = 0x1p-50;

// Largest distance between a curve and what replaces it, for example an
// ellipse stored as cubics.
inline constexpr double kCurve = 1e-3;

// An arc that rises less than this above its chord is a line. Its radius would
// grow without limit and could not be written to a file.
inline constexpr double kFlatArc = 1e-9;

// Default gap that "join" closes. The user can change it for each call.
inline constexpr double kJoinGap = 1e-2;

// How much each side of the leftover of a sheet may be shorter than the largest one possible.
// Finding it exactly along slanted and round outlines would be work for less than a saw takes.
inline constexpr double kLeftoverStep = 0.1;
// On sheets longer than 10 m this share of the longer side instead, or it would take minutes and
// gigabytes on the largest ones.
inline constexpr double kLeftoverShare = 1e-5;

// Lines that chop waste look for their ways on a grid of about this many nodes: 5 mm apart on a
// sheet of 2.5 m by 1.25 m. Only which gaps they take depends on it, not how near they come.
inline constexpr double kChopNodes = 120000.0;

// How far a piece of an arc may rise above the line between its ends while such lines are looked
// for. Distances are measured to the arc itself, so only the time depends on it.
inline constexpr double kChopRise = 0.05;

// A piece of such a line that is shorter cuts nothing that is worth plunging for.
inline constexpr double kShortestChop = 1.0;

// Radians. An arc of a file that lacks at most this to a full turn is a circle or a whole
// ellipse: some programs write the angle with six digits. On a 1 m circle it is 0.01 mm. On a
// far greater one it is a gap that can be seen, so what is missing is compared with kJoinGap too.
inline constexpr double kFullTurn = 1e-5;

// Radians, and also a ratio of lengths. Two directions that differ by no more make no corner, and
// two handles whose lengths differ by at most that share are equally long. Files that give points
// with four digits are this far off with handles of 0.1 mm.
inline constexpr double kSmooth = 1e-3;

// Radians, 0.006 degrees. A corner is at the limit of a tool if its angle is no farther than this
// from it: which side the last digit is on must not decide it. Files that give points with three
// digits are this far off with edges of 10 mm.
inline constexpr double kSameAngle = 1e-4;

// Error allowed when measuring the length of a cubic. Lengths are shown with at
// most three decimals.
inline constexpr double kLength = 1e-7;

// Ratio, no unit. A transform that stretches a circle by at most this still
// counts as uniform. Rounding in rotations is about 1e-16. On a 10 m circle this
// is an error of 1e-8 mm. Sizes that a matrix can still enlarge are compared as this share of
// the larger one.
inline constexpr double kCircleDistortion = 1e-12;

// Ratio, no unit. A transform whose smaller scale is at most this share of the
// larger one has no usable inverse.
inline constexpr double kFlattened = 1e-12;

// Two arcs that run into each other are of one circle if their curvatures differ by no more than
// this share. A ratio, no unit.
inline constexpr double kSameCurvature = 1e-6;

} // namespace hobel::geom::tol
