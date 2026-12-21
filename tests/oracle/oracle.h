// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <vector>

namespace oracle {
struct Point {
    double x, y;
};

struct Segment {
    enum class Kind { line, arc, cubic };
    Kind kind;
    Point end;
    double bulge{};
    Point first{}, second{};
};

// Each contour returns explicitly to its start. All contours together
// describe one region by parity, irrespective of orientation.
struct Contour {
    Point start;
    std::vector<Segment> segments;
};
using Region = std::vector<Contour>;

enum class Operation { unite, intersect, subtract };
enum class Verdict { pass, mismatch, inconclusive };
struct Report {
    Verdict verdict;
    const char* reason;
    Point witness{};
};

// Positive amount grows material, negative amount erodes it.
Report offset(const Region& source, double amount, const Region& result);
Report booleanOp(const Region& a, const Region& b, Operation op, const Region& result);

// One convex corner of an inside cut. The two neighbours lie on
// straight edges. Radius includes any clearance.
Report dogbone(const Region& original, Point before, Point tip, Point after, double radius,
               const Region& result);
} // namespace oracle
