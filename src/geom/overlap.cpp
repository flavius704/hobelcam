// SPDX-License-Identifier: EUPL-1.2
#include "geom/overlap.h"

#include "geom/compare.h"
#include "geom/intersect.h"

namespace hobel::geom::detail {

double distanceTo(const Segment& segment, Vec2 p) {
    return distance(segment.pointAt(nearestParameter(segment, p)), p);
}

Segment part(const Segment& segment, double from, double to) {
    Segment rest = to < 1.0 ? segment.split(to).first : segment;
    return from > 0.0 ? rest.split(from / to).second : rest;
}

// Lines, arcs and cubics that are the same for any way at all are the same until one of them
// ends. So only the stretches between ends need a look, and two curves that merely touch are
// not taken for one.
std::vector<Stretch> commonStretches(const Segment& a, const Segment& b) {
    std::array<double, 4> cuts{0.0, nearestParameter(a, b.start()), nearestParameter(a, b.end()),
                               1.0};
    std::ranges::sort(cuts);
    const bool areLines = a.kind() == Segment::Kind::Line && b.kind() == Segment::Kind::Line;
    std::vector<Stretch> all;
    for (std::size_t i = 0; i + 1 < cuts.size(); ++i) {
        const double from = cuts[i];
        const double to = cuts[i + 1];
        if (!(to > from))
            continue;
        const auto isNear = [&](double sample) {
            return isNothing(distanceTo(b, a.pointAt(from + (to - from) * sample)), tol::kCurve);
        };
        if (!isNear(0.0) || !isNear(1.0) || (!areLines && !std::ranges::all_of(kSamples, isNear)))
            continue;
        const double size =
            areLines ? distance(a.pointAt(from), a.pointAt(to)) : part(a, from, to).length();
        if (isSomething(size, tol::kCurve)) // or b only ends here
            all.push_back({from, to, size});
    }
    return all;
}

// A stretch in common ends where one of the two does. So two of the four ends have to be at
// the other one, which rules out nearly all that cross.
bool canOverlap(const Segment& a, const Bounds& boxOfA, const Segment& b, const Bounds& boxOfB) {
    const auto endsIn = [](const Segment& ends, const Bounds& in) {
        const Bounds box = grown(in, 2.0 * tol::kCurve);
        return int(touch(box, {ends.start(), ends.start()})) +
               int(touch(box, {ends.end(), ends.end()}));
    };
    return endsIn(a, boxOfB) + endsIn(b, boxOfA) >= 2;
}

} // namespace hobel::geom::detail
